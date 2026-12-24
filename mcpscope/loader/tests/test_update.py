"""Mandatory loader update scenarios (except "replacement is impossible without confirmation" — test_no_bypass.py)."""
import struct

import pytest
from conftest import M, path, read_payload

NEW = M.make_image(30000, version=0x02000001, build='mcpscope-ldr1b')


def put_new(dev, data=NEW):
    for st, out, text, _ in dev.write_file(M.LDR_NEW, data):
        assert st == M.OK, text


def accept(dev):
    st, out, text, det = dev.update()
    assert st == M.OK, (text, det)
    s = M.parse_stat(out)
    assert s['state'] == M.UPD_WAIT
    return s


def show(dev):
    """The screen is free: the question appears in the first tick."""
    dev.run(16)
    assert dev.d.phase() == 1


# ------------------------------------------------------------------ confirmation (positive case)
def test_confirmed_update_replaces_and_checks(dev):
    old = dev.loader()
    put_new(dev)
    s = accept(dev)
    assert (s['new_len'], s['new_crc']) == (len(NEW), M.crc(NEW))
    assert s['new_has_desc'] == 1 and s['new_version'] == 0x02000001 and s['new_build'] == 'mcpscope-ldr1b'
    assert s['old_known'] == 1 and (s['old_len'], s['old_crc']) == (len(old), M.crc(old))
    assert s['self_version'] == 0x02000000 and s['self_build'] == 'mcpscope-ldr1'
    show(dev)
    dev.run(1100)                                       # the first second
    assert dev.run(2100, 1, M.OK_XY) == 1               # 2 s hold on "update"
    dev.run(32)
    s = dev.stat()
    assert s['state'] == M.UPD_DONE and not s['flags'] & M.UF_TMP_LEFT
    assert dev.loader() == NEW
    assert not dev.exists(M.LDR_NEW)                    # step 7: the temporary file is deleted after the check
    assert M.fsmodel.fsck(dev.d)['bad_chain'] == []


# ------------------------------------------------------------------ decline, silence, repeat no earlier than 60 s
def test_cancel_changes_nothing_and_cooldown(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1200)
    dev.tap(M.NO_XY)
    s = dev.stat()
    assert s['state'] == M.UPD_DECLINED
    assert dev.loader() == old and dev.d.get(M.LDR_NEW)[1] == NEW     # the temporary file stays (the installer will delete it)
    st, _, _, det = dev.update()
    assert st == M.E_STATE and det == M.UR['COOLDOWN']
    dev.run(59000)
    assert dev.update()[3] == M.UR['COOLDOWN']
    dev.run(1100)
    accept(dev)                                         # after 60 s — allowed again


def test_no_answer_is_refusal(dev):
    old = dev.loader()
    put_new(dev)
    s = accept(dev)
    assert s['left'] == 60
    dev.run(30000)
    assert dev.stat()['left'] == 30
    dev.run(30100)
    s = dev.stat()
    assert s['state'] == M.UPD_TIMEOUT
    assert dev.loader() == old and dev.exists(M.LDR_NEW)
    assert dev.update()[3] == M.UR['COOLDOWN']


def test_menu_frozen_while_question(dev):
    put_new(dev)
    accept(dev)
    assert dev.d.busy()
    st, _, _, _ = dev.cmd(M.C_APP_START, b'\0')
    assert st == M.E_BUSY and dev.d.mode() == 0


# ------------------------------------------------------------------ touch shorter than 2 s; the first second; moving off the button
@pytest.mark.parametrize('hold', [16, 500, 1000, 1500, 1900, 1980])
def test_short_hold_does_nothing(dev, hold):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    for _ in range(5):
        assert dev.run(hold, 1, M.OK_XY) == 0
        dev.run(48)
    assert dev.stat()['state'] == M.UPD_WAIT and dev.loader() == old


def test_hold_exactly_two_seconds(dev):
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    assert dev.run(2000 + 16, 1, M.OK_XY) == 1


def test_touch_in_first_second_not_accepted_even_if_held(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(500)
    assert dev.run(5000, 1, M.OK_XY) == 0               # started in the first second — not accepted until released
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_WAIT and dev.loader() == old


def test_cancel_in_first_second_ignored(dev):
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(300)
    dev.tap(M.NO_XY)
    assert dev.stat()['state'] == M.UPD_WAIT


def test_sliding_into_button_does_not_count(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    dev.run(200, 1, M.OUTSIDE_XY)                       # a touch outside the buttons
    assert dev.run(3000, 1, M.OK_XY) == 0               # moved onto "update" — does not count
    dev.run(32)
    dev.run(500, 1, M.OK_XY)
    dev.run(100, 1, M.OUTSIDE_XY)                       # moved off the button — the count is reset
    assert dev.run(3000, 1, M.OK_XY) == 0
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_WAIT and dev.loader() == old


def test_outside_touch_does_nothing(dev):
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    l, r = dev.d.key_box(dev.now, M.K_LEFT), dev.d.key_box(dev.now, M.K_RIGHT)
    assert l[2] < r[0] and l[1::2] == r[1::2]           # the safe key at the left, a gap between them
    y = (l[1] + l[3]) // 2
    for xy in [(5, 5), (511, 300), (l[2] + 2, y), (l[0] - 2, y), (r[2] + 2, y), (r[0] + 20, r[1] - 4), (l[0] + 20, l[3] + 4),
               (170, 525), (850, 525)]:                 # the last two: the middle of the keys of 2.6.0
        dev.tap(xy, 2500)
    assert dev.stat()['state'] == M.UPD_WAIT


# ------------------------------------------------------------------ finger on the screen when the question appears
def test_finger_on_screen_when_question_comes(dev):
    old = dev.loader()
    put_new(dev)
    dev.run(200, 1, M.OK_XY)                            # the finger is already on "update"
    accept(dev)
    assert dev.run(5000, 1, M.OK_XY) == 0               # held — no question, no confirmation
    assert dev.d.phase() == 0
    dev.run(400)                                        # lifted, 0.4 s passed — not yet
    assert dev.d.phase() == 0
    dev.run(50, 1, M.OK_XY)                             # touched again — wait anew
    dev.run(450)
    assert dev.d.phase() == 0
    dev.run(100)
    assert dev.d.phase() == 1                           # 0.5 s free — the question appeared
    assert dev.run(3000, 1, M.OK_XY) == 0               # the first second — not accepted until released
    dev.run(32)
    assert dev.loader() == old
    assert dev.run(2100, 1, M.OK_XY) == 1               # a new touch after the first second — accepted


# ------------------------------------------------------------------ invalid temporary file
def corrupt(data, off, val):
    b = bytearray(data)
    struct.pack_into('<I', b, off, val)
    return bytes(b)


BAD_FILES = {
    'empty': b'',
    'header only': NEW[:32],
    'truncated': NEW[:-4],
    'truncated by 1': NEW[:-1],
    'extra byte': NEW + b'\0',
    'checksum': corrupt(NEW, 20, struct.unpack_from('<I', NEW, 20)[0] ^ 1),
    'magic': corrupt(NEW, 0, 0x50434d45),
    'header version 2': corrupt(NEW, 4, 2),
    'address': corrupt(NEW, 8, 0x43800000),
    'size 0': corrupt(NEW, 12, 0),
    'size not a multiple of 4': corrupt(NEW, 12, len(NEW) - 32 - 2),
    'size > 8 MB': corrupt(NEW, 12, 0x00800004),
    'entry point = size': corrupt(NEW, 16, len(NEW) - 32),
    'body corrupted': NEW[:1000] + bytes([NEW[1000] ^ 0x80]) + NEW[1001:],
}


@pytest.mark.parametrize('name', list(BAD_FILES))
def test_bad_temp_file_refused_no_question(dev, name):
    old = dev.loader()
    data = BAD_FILES[name]
    if data:
        put_new(dev, data)
    else:
        assert dev.cmd(M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + path(M.LDR_NEW))[0] == M.OK
    st, _, text, det = dev.update()
    assert st == M.E_BAD_ARG and det == M.UR['BAD_FILE'], (name, text)
    assert dev.stat()['state'] == M.UPD_NONE and not dev.d.busy() and dev.loader() == old


def test_no_temp_file(dev):
    st, _, _, det = dev.update()
    assert st == M.E_BAD_ARG and det == M.UR['NO_FILE']


# ------------------------------------------------------------------ battery below the threshold
def test_battery_below_threshold(dev):
    put_new(dev)
    dev.d.set_batt(3)
    assert dev.update()[3] == M.UR['BATT_LOW']
    dev.d.set_batt(0xFF)
    assert dev.update()[3] == M.UR['BATT_UNKNOWN']
    for b in (3, 0xFF):                                 # file writes too
        dev.d.set_batt(b)
        st, _, _, _ = dev.write_file(M.LDR_NEW, NEW)[0]
        assert st == M.E_STATE
        assert dev.cmd(M.C_FILE_DELETE, path(M.LDR_NEW))[0] == M.E_STATE
        assert dev.cmd(M.C_MKDIR, path('/apps/X'))[0] == M.E_STATE
    dev.d.set_batt(4)
    accept(dev)


def test_battery_drops_during_question(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    dev.d.set_batt(3)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    s = dev.stat()
    assert s['state'] == M.UPD_FAIL_COND and s['cond'] == M.UR['BATT_LOW']
    assert dev.loader() == old and dev.d.get(M.LDR_NEW)[1] == NEW


# ------------------------------------------------------------------ writing the temporary file during the question
def test_temp_file_locked_while_question(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    other = M.make_image(30000, seed=7)
    for phase_ms in (0, 600, 1500):                    # before it appears, in the first second, after
        dev.run(phase_ms)
        assert all(r[0] == M.E_BUSY for r in dev.write_file(M.LDR_NEW, other))
        assert dev.cmd(M.C_FILE_DELETE, path(M.LDR_NEW))[0] == M.E_BUSY
        assert dev.cmd(M.C_FILE_RENAME, path('/apps/BARE.BIN') + path('/apps/B2.BIN'))[0] == M.E_BUSY
        assert dev.cmd(M.C_MKDIR, path('/apps/Q'))[0] == M.E_BUSY
        assert dev.d.get(M.LDR_NEW)[1] == NEW
    assert dev.cmd(M.C_FILE_READ, read_payload(M.LDR_NEW))[0] == M.OK      # reading is allowed
    assert dev.update()[0] == M.E_BUSY                  # a second request — "busy"
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == NEW and dev.loader() != old
    assert dev.write_file(M.LDR_NEW, other)[0][0] == M.OK    # afterwards — allowed again


# ------------------------------------------------------------------ check against what was shown
def test_temp_changed_behind_the_loader_is_caught(dev):
    """A file replaced bypassing the loader after the question (impossible on the device: writes are blocked) is not installed:
    the copy is checked against what was shown; the result is "copy mismatch", the temporary file is "not intact"."""
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    other = M.make_image(30000, seed=9)
    dev.d.put(M.LDR_NEW, other)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    s = dev.stat()
    assert s['state'] == M.UPD_FAIL_COPY
    assert s['flags'] & M.UF_OLD_KNOWN and not s['flags'] & (M.UF_FILE_NEW | M.UF_FILE_OLD | M.UF_TMP_OK)
    assert dev.loader() == other                        # the copy failed the check: the loader file ≠ what was shown
    # a repeat — with a new question, not counted as a decline
    assert dev.update()[0] == M.OK


# ------------------------------------------------------------------ descriptor
def test_descriptor_variants(dev):
    cases = [
        (M.make_image(20000, desc=False), 0),                                   # the old r7j: "version unknown"
        (M.make_image(20000, desc_at=4096 - 40), 1),                            # the last position within 4096
        (M.make_image(20000, desc_at=4096), 0),                                 # beyond the limit — not searched
        (M.make_image(20000, desc_at=0x2a), 0),                                 # not on a 4-byte boundary
    ]
    bad = bytearray(M.make_image(20000))
    bad[32 + 0x288 + 36] ^= 1                                                   # the check word is corrupted
    cases.append((M.mkplugin.pack(bytes(bad[32:]), 0), 0))
    for data, has in cases:
        dev.d.put(M.LDR_NEW, data)
        r, ii = dev.d.img_check(M.LDR_NEW)
        assert r == 0 and ii['has_desc'] == has and ii['len'] == len(data) and ii['crc'] == M.crc(data)


def test_r7j_as_temp_is_valid_without_descriptor(dev):
    r7j = open(M.os.path.join(M.ROOT, 'patch', 'build', 'DPOSMCP-launcher8-r7j.BIN'), 'rb').read()
    put_new(dev, r7j)
    s = accept(dev)
    assert s['new_has_desc'] == 0 and s['new_len'] == 24004


# ------------------------------------------------------------------ link loss at every step
def test_link_break_step3_partial_temp(dev):
    old = dev.loader()
    n = len(M.fsmodel.file_write_payloads(M.LDR_NEW, NEW, 4096))
    for k in range(1, n):
        dev.write_file(M.LDR_NEW, NEW, chunks=k)        # the link dropped after k chunks
        assert dev.update()[3] == M.UR['BAD_FILE']
        assert dev.loader() == old


def test_link_break_after_request_operator_confirms(dev):
    put_new(dev)
    accept(dev)                                         # then the PC is silent
    show(dev)
    dev.run(1100)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(5000)
    assert dev.loader() == NEW and not dev.exists(M.LDR_NEW)
    s = dev.stat()                                      # the PC came back — sees the result
    assert s['state'] == M.UPD_DONE


def test_link_break_after_request_nobody_answers(dev):
    old = dev.loader()
    put_new(dev)
    accept(dev)
    dev.run(61000)
    assert dev.stat()['state'] == M.UPD_TIMEOUT and dev.loader() == old


def test_link_break_lost_update_response_retry(dev):
    put_new(dev)
    accept(dev)                                         # the reply is lost — the PC repeats the request
    st, _, _, det = dev.update()
    assert st == M.E_BUSY and det == M.UR['BUSY']
    assert dev.stat()['state'] == M.UPD_WAIT            # the PC learns the state via STAT


def test_link_break_after_done(dev):
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(1100)
    dev.run(2100, 1, M.OK_XY)
    dev.run(100)
    dev.run(600000)                                     # the PC did not come; the loader keeps working
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == NEW


def test_step6_journal_smoke(dev):
    """Interface for L1-V: steps 6–7 on their own over the write log (interruption snapshots — task L1-V)."""
    put_new(dev)
    dev.d.journal_start()
    r, flags = dev.d.replace()
    dev.d.journal_stop()
    assert r == 0 and flags & M.UF_OLD_KNOWN
    assert dev.d.journal_len() > 0 and dev.loader() == NEW
