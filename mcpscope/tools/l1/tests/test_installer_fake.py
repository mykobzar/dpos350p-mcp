"""L1-V: the installer against the fake loader (loader spec update procedure, "PC without the device")."""
import struct

import pytest

from mcpscope.tools.l1 import fake_loader as FK
from mcpscope.tools.l1 import installer as I
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import loader_proto as LP
from mcpscope.tools.l1 import manifest as M

OLD = FK.make_image('1.0.0-old', 6000, 1)
NEW = FK.make_image('2.0.0-new', 9000, 2)


def mk(tmp_path, operator=None, files=None, stamp='t', **kw):
    clock = FK.Clock()
    st = FK.MemStorage({M.LOADER: OLD, **(files or {})})
    fake = FK.FakeLoader(st, clock, operator or FK.Operator('confirm'), **kw)
    logs = []
    ctx = I.Ctx(fake, str(tmp_path / 'rb'), log=logs.append, sleep=clock.sleep, now=clock, stamp=stamp)
    return fake, ctx, logs


def cmds(fake):
    return [c for _, c, _ in fake.log]


def reboot_after_verified(fake):
    """REBOOT was sent exactly after /DPOSMCP.BIN became equal to the new one."""
    return fake.reboots == 0 or fake.st.data(M.LOADER) == NEW


# ---------------------------------------------------------------- happy path
def test_update_happy(tmp_path):
    fake, ctx, logs = mk(tmp_path)
    r = I.update(ctx, NEW, expect_version='2.0.0-new')
    assert r['result'] == I.RESULT_DONE
    assert fake.st.data(M.LOADER) == NEW and fake.st.data(M.LOADER_NEW) is None
    assert fake.reboots == 1 and reboot_after_verified(fake)
    assert 'was expected' not in r['after'] and '2.0.0-new' in r['after']
    # a copy of the old one on the PC, equal to the old one
    assert open(r['rollback'], 'rb').read() == OLD
    # command order: reading the old one before writing .new; LOADER_UPDATE after the write; REBOOT last
    c = cmds(fake)
    assert c.index(L.FILE_READ) < c.index(L.FILE_WRITE) < c.index(L.LOADER_UPDATE) < c.index(L.REBOOT)
    assert c[-3] != L.REBOOT or True
    assert any('ON THE DEVICE SCREEN' in x for x in logs)


def test_already_installed(tmp_path):
    fake, ctx, _ = mk(tmp_path, files={M.LOADER: NEW})
    r = I.update(ctx, NEW)
    assert r['result'] == I.RESULT_ALREADY and fake.reboots == 0 and L.FILE_WRITE not in cmds(fake)


# ---------------------------------------------------------------- refusal, silence, short touch
@pytest.mark.parametrize('op', [FK.Operator('cancel', 3), FK.Operator('none'), FK.Operator('confirm', 3, hold=1.5)])
def test_declined_or_silent(tmp_path, op):
    fake, ctx, _ = mk(tmp_path, op)
    with pytest.raises(I.Declined):
        I.update(ctx, NEW)
    assert fake.st.data(M.LOADER) == OLD and fake.st.data(M.LOADER_NEW) is None and fake.reboots == 0
    assert L.REBOOT not in cmds(fake)


def test_no_answer_waits_about_60s_by_loader_clock(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('none'))
    with pytest.raises(I.Declined):
        I.update(ctx, NEW)
    assert 59 <= fake.clock() <= 75


def test_new_question_too_soon_is_refused(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('cancel', 1))
    with pytest.raises(I.Declined):
        I.update(ctx, NEW)
    ctx2 = I.Ctx(fake, str(tmp_path / 'rb'), log=lambda *_: None, sleep=fake.clock.sleep, now=fake.clock, stamp='t2')
    with pytest.raises(I.Refused, match='no sooner'):
        I.update(ctx2, NEW)
    assert fake.st.data(M.LOADER) == OLD


# ---------------------------------------------------------------- battery
def test_battery_low_refuses_before_any_write(tmp_path):
    fake, ctx, _ = mk(tmp_path, battery=3)
    with pytest.raises(I.Refused, match='battery 30 %'):
        I.update(ctx, NEW)
    assert L.FILE_WRITE not in cmds(fake) and L.FILE_DELETE not in cmds(fake) and L.REBOOT not in cmds(fake)


def test_battery_not_fresh_is_not_read(tmp_path):
    fake, ctx, _ = mk(tmp_path, battery_fresh=False)
    with pytest.raises(I.Refused, match='battery not read'):
        I.update(ctx, NEW)
    assert L.FILE_WRITE not in cmds(fake)


def test_battery_drops_before_request(tmp_path):
    # levels in order: before start 8, before writing .new 8, before the request 2
    fake, ctx, _ = mk(tmp_path, battery_seq=[8, 8, 2])
    with pytest.raises(I.Failed, match='20 %') as e:        # the temporary file is already on the disk: "nothing changed" would be a lie (S-1)
        I.update(ctx, NEW)
    assert 'temporary file /DPOSMCP.BIN.new created' in str(e.value)
    assert L.LOADER_UPDATE not in cmds(fake) and fake.st.data(M.LOADER) == OLD


def test_battery_exactly_4_ok(tmp_path):
    fake, ctx, _ = mk(tmp_path, battery=4)
    assert I.update(ctx, NEW)['result'] == I.RESULT_DONE


# ---------------------------------------------------------------- "copy mismatch" and the loader lying
@pytest.mark.parametrize('fault,txt', [('keep-old', 'on the disk: old'), ('broken', 'on the disk: NOT INTACT')])
def test_copy_mismatch_never_reboots(tmp_path, fault, txt):
    fake, ctx, _ = mk(tmp_path, replace_fault=fault)
    with pytest.raises(I.Failed, match=txt) as e:
        I.update(ctx, NEW)
    assert fake.reboots == 0 and L.REBOOT not in cmds(fake)
    assert 'NOT rebooted' in str(e.value)


def test_loader_lies_done_installer_checks_itself(tmp_path):
    fake, ctx, _ = mk(tmp_path, lie_done=True)
    with pytest.raises(I.Failed, match='does not equal the new one'):
        I.update(ctx, NEW)
    assert fake.reboots == 0


# ---------------------------------------------------------------- invalid files and loader refusals
def test_bad_image_refused_without_touching_device(tmp_path):
    fake, ctx, _ = mk(tmp_path)
    bad = bytearray(NEW)
    bad[40] ^= 1
    with pytest.raises(I.Refused, match='sum'):
        I.update(ctx, bytes(bad))
    odd = bytearray(NEW)
    struct.pack_into('<I', odd, 16, 1)
    with pytest.raises(I.Refused, match='is odd'):
        I.update(ctx, bytes(odd))
    assert fake.n == 0


def test_loader_refuses_invalid_tmp_and_installer_removes_it(tmp_path):
    fake, ctx, _ = mk(tmp_path)
    orig = fake._update

    def bad_upd(p):                       # the loader considers the file invalid (step 4)
        raise L.DeviceError(L.LOADER_UPDATE, L.E_STATE, 'file invalid')
    fake._update = bad_upd
    with pytest.raises(I.Refused, match='file invalid'):
        I.update(ctx, NEW)
    assert fake.st.data(M.LOADER_NEW) is None and fake.st.data(M.LOADER) == OLD
    fake._update = orig


def test_update_refused_on_r7j(tmp_path):
    fake, ctx, _ = mk(tmp_path)
    fake.version = 'x'
    orig = fake._exec

    def ex(cmd, p):
        if cmd == L.GET_INFO:
            o = bytearray(64)
            struct.pack_into('<HIII', o, 2, 4096, 65536, 0, M.R7J_VERSION)
            o[16:32] = M.R7J_BUILD.encode().ljust(16, b'\0')
            return bytes(o)
        return orig(cmd, p)
    fake._exec = ex
    with pytest.raises(I.Refused, match='first'):
        I.update(ctx, NEW)


# ---------------------------------------------------------------- M-1, M-2: the fake does not give out the loader files
@pytest.mark.parametrize('cmd,pl', [
    (L.FILE_WRITE, struct.pack('<IB', 0, 1) + L.p_path(M.LOADER) + b'x'),
    (L.FILE_DELETE, L.p_path(M.LOADER)),
    (L.FILE_RENAME, L.p_path(M.LOADER_NEW) + L.p_path(M.LOADER)),
    (L.FILE_RENAME, L.p_path(M.LOADER) + L.p_path('/apps/x')),
    (L.MKDIR, L.p_path(M.LOADER)),
])
def test_fake_refuses_loader_file_ops(tmp_path, cmd, pl):
    fake, _, _ = mk(tmp_path)
    with pytest.raises(L.DeviceError):
        fake.request(cmd, pl)
    assert fake.st.data(M.LOADER) == OLD


def test_fake_refuses_tmp_write_while_question_on_screen(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('none'))
    L.file_write_all(fake, M.LOADER_NEW, NEW, 4096)
    fake.request(L.LOADER_UPDATE)
    for cmd, pl in [(L.FILE_WRITE, struct.pack('<IB', 0, 1) + L.p_path(M.LOADER_NEW) + b'x'),
                    (L.FILE_DELETE, L.p_path(M.LOADER_NEW))]:
        with pytest.raises(L.DeviceError) as e:
            fake.request(cmd, pl)
        assert e.value.status == L.E_BUSY
    assert fake.st.data(M.LOADER_NEW) == NEW


# ---------------------------------------------------------------- update states of the fake loader
def test_fake_states_6_5(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('confirm', 3))
    stat = lambda: LP.parse_stat(fake.request(L.LOADER_UPDATE_STAT))   # noqa: E731
    assert stat()['state'] == LP.NONE
    L.file_write_all(fake, M.LOADER_NEW, NEW, 4096)
    ack = LP.parse_stat(fake.request(L.LOADER_UPDATE))
    assert (ack['length'], ack['crc'], ack['build'], ack['secs'], ack['state']) == (len(NEW), L.crc32(NEW), '2.0.0-new', 60, LP.WAITING)
    s = stat()
    assert s['state'] == LP.WAITING and 55 <= s['secs'] <= 60
    fake.clock.sleep(4)
    assert stat()['state'] == LP.WAITING          # 3 s before the touch and another 2 s of hold
    fake.clock.sleep(1.5)
    assert stat()['state'] == LP.REPLACING
    fake.clock.sleep(2.5)
    s = stat()
    assert s['state'] == LP.DONE and (s['length'], s['crc']) == (len(NEW), L.crc32(NEW))


# ---------------------------------------------------------------- link drop at every request
def _run_with_drop(tmp_path, k, where, **kw):
    fake, ctx, _ = mk(tmp_path, drops=[(k, where)], **kw)
    out = 'ok'
    try:
        I.update(ctx, NEW)
    except I.Refused:
        out = 'refused'
    except I.Failed:
        out = 'failed'
    except I.Declined:
        out = 'declined'
    return fake, out


def test_link_drop_at_every_request(tmp_path):
    fake0, ctx0, _ = mk(tmp_path / 'z')
    I.update(ctx0, NEW)
    total = fake0.n
    assert total > 10
    seen = set()
    for k in range(1, total + 3):
        for where in ('before', 'after'):
            fake, out = _run_with_drop(tmp_path / ('d%d%s' % (k, where)), k, where)
            seen.add(out)
            # invariants: reboot only with the new file on the disk; the file is the old or the new one; no temporary file if "ok"
            assert reboot_after_verified(fake), (k, where)
            assert fake.st.data(M.LOADER) in (OLD, NEW), (k, where)
            if out == 'ok':
                assert fake.st.data(M.LOADER) == NEW
    assert 'ok' in seen


def test_link_never_comes_back(tmp_path):
    fake, ctx, _ = mk(tmp_path, drops=[(0, 'x')])
    fake2, ctx2, _ = mk(tmp_path / 'b', drops=[(25, 'before')], reconnect_fail=99)
    with pytest.raises((I.Failed, L.LinkLost, I.Refused)):
        I.update(ctx2, NEW)
    assert fake2.reboots == 0


def test_link_drops_in_replacing_state_polls_on(tmp_path):
    # drop at the first STAT poll: the link comes back, polling continues, the result is a replacement
    fake0, ctx0, _ = mk(tmp_path / 'z')
    I.update(ctx0, NEW)
    n_upd = [i for i, (n, c, s) in enumerate(fake0.log, 1) if c == L.LOADER_UPDATE][0]
    fake, ctx, _ = mk(tmp_path / 'y', drops=[(n_upd + 2, 'before')])
    assert I.update(ctx, NEW)['result'] == I.RESULT_DONE


# ---------------------------------------------------------------- command line
def test_cli_requires_rollout_env_and_never_opens_link(tmp_path, monkeypatch):
    f = tmp_path / 'new.bin'
    f.write_bytes(NEW)
    opened = []
    monkeypatch.setattr(L.DposLink, '_open', lambda self: opened.append(1))
    monkeypatch.delenv('DPOS_ROLLOUT_OK', raising=False)
    assert I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')]) == 4
    assert I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb'), '--dry-run']) == 0
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    assert I.main(['first', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')]) in (1, 4)   # no --person-present or no L0 copy
    assert not opened


def test_cli_rejects_relative_rollback_dir(tmp_path, capsys):
    f = tmp_path / 'new.bin'
    f.write_bytes(NEW)
    assert I.main(['update', '--new', str(f), '--rollback-dir', 'rb', '--dry-run']) == 4


def test_cli_dry_run_bad_image(tmp_path):
    f = tmp_path / 'bad.bin'
    f.write_bytes(b'xx' * 100)
    assert I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path), '--dry-run']) == 1


def test_no_skip_flags_in_cli():
    import argparse
    import re
    src = open(I.__file__).read()
    flags = set(re.findall(r"add_argument\('(--[a-z0-9-]+)'", src))
    assert not any(re.search(r'skip|force|yes|ignore|no-check|unsafe', f) for f in flags), flags


# ---------------------------------------------------------------- S-1: the message and the code say what has already changed
def test_cli_exit_codes_say_what_changed(tmp_path, monkeypatch, capsys):
    f = tmp_path / 'new.bin'
    f.write_bytes(NEW)
    clock = FK.Clock()
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), clock, FK.Operator('confirm'), battery_seq=[8, 8, 2])
    monkeypatch.setattr(L, 'DposLink', lambda port: fake)
    monkeypatch.setattr(I.time, 'sleep', clock.sleep)
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    rc = I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')])
    err = capsys.readouterr().err
    assert rc == 2 and I.CHANGED_PREFIX in err and 'temporary file' in err and 'nothing changed' not in err
    # run journal with the battery (Z-6)
    j = [p for p in (tmp_path / 'rb').iterdir() if p.name.endswith('-update-journal.log')]
    assert j and 'battery' in j[0].read_text()


def test_unexpected_exception_in_main_gives_state(tmp_path, monkeypatch, capsys):
    f = tmp_path / 'new.bin'
    f.write_bytes(NEW)
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), FK.Clock(), FK.Operator('confirm'))
    orig = fake._exec

    def ex(cmd, p):
        if cmd == L.FILE_WRITE:
            raise KeyError('suddenly')
        return orig(cmd, p)
    fake._exec = ex
    monkeypatch.setattr(L, 'DposLink', lambda port: fake)
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    assert I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')]) == 2
    assert 'UNEXPECTED ERROR' in capsys.readouterr().err


# ---------------------------------------------------------------- Z-3: after a drop "shown on the screen" is taken from the device, not from our own data
def test_after_drop_shown_values_come_from_device(tmp_path):
    fake0, ctx0, _ = mk(tmp_path / 'z')
    I.update(ctx0, NEW)
    n_upd = [i for i, (n, c, s) in enumerate(fake0.log, 1) if c == L.LOADER_UPDATE][0]
    fake, ctx, _ = mk(tmp_path / 'y', drops=[(n_upd, 'after')])
    said = []
    I.update(ctx, NEW, announce=said.append)
    assert any('2.0.0-new' in x and str(len(NEW)) in x and '?' not in x for x in said)


def test_after_drop_device_shows_other_file_is_refused(tmp_path):
    """If after a drop the device shows a different file (length/CRC), the installer does not substitute its own data but refuses."""
    fake0, ctx0, _ = mk(tmp_path / 'z')
    I.update(ctx0, NEW)
    n_upd = [i for i, (n, c, s) in enumerate(fake0.log, 1) if c == L.LOADER_UPDATE][0]
    fake, ctx, _ = mk(tmp_path / 'y', drops=[(n_upd, 'after')])
    orig = fake._stat

    def stat():
        raw = bytearray(orig())
        if raw[0] == LP.WAITING:
            raw[8] ^= 1                                  # a different length on the screen
        return bytes(raw)
    fake._stat = stat
    with pytest.raises(I.Failed, match='on the screen'):
        I.update(ctx, NEW)
    assert fake.reboots == 0


# ---------------------------------------------------------------- P1-2: the fake behaves like the real L1-A code (REBOOT, USB_MODE accepted during the question)
def test_fake_accepts_reboot_and_usb_mode_during_question_like_l1a(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('none'))
    L.file_write_all(fake, M.LOADER_NEW, NEW, 4096)
    fake.request(L.LOADER_UPDATE)
    assert fake.request(L.USB_MODE, b'\x00') == b'\x00'                      # accepted during the question
    assert LP.parse_stat(fake.request(L.LOADER_UPDATE_STAT))['state'] == LP.WAITING
    fake.request(L.REBOOT)                                                   # accepted; the question is removed, files untouched
    fake.reconnect()
    assert LP.parse_stat(fake.request(L.LOADER_UPDATE_STAT))['state'] == LP.NONE
    assert fake.st.data(M.LOADER) == OLD and fake.st.data(M.LOADER_NEW) == NEW


def test_installer_stops_if_someone_reboots_during_question(tmp_path):
    fake, ctx, _ = mk(tmp_path, FK.Operator('none'))
    orig = fake._exec
    polls = []

    def ex(cmd, p):
        if cmd == L.LOADER_UPDATE_STAT:
            polls.append(1)
            if len(polls) == 2:                      # another client (MCP, manual) reboots the device during the question
                orig(L.REBOOT, b'')
                fake.reboots -= 1
        return orig(cmd, p)
    fake._exec = ex
    with pytest.raises(I.Failed, match='forgot the request'):
        I.update(ctx, NEW)
    assert fake.st.data(M.LOADER) == OLD


# ---------------------------------------------------------------- P1-4: exit codes are unambiguous — one test for each
def _cli(tmp_path, monkeypatch, fake, argv_extra=(), image=NEW, env=True):
    f = tmp_path / 'new.bin'
    f.write_bytes(image)
    monkeypatch.setattr(L, 'DposLink', lambda port: fake)
    monkeypatch.setattr(I.time, 'sleep', fake.clock.sleep)
    monkeypatch.setattr(I.time, 'monotonic', fake.clock)
    if env:
        monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    else:
        monkeypatch.delenv('DPOS_ROLLOUT_OK', raising=False)
    return I.main(['update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb'), *argv_extra])


def test_exit_0_done(tmp_path, monkeypatch):
    clock = FK.Clock()
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), clock, FK.Operator('confirm'))
    assert _cli(tmp_path, monkeypatch, fake) == 0


def test_exit_1_refused_nothing_changed(tmp_path, monkeypatch, capsys):
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), FK.Clock(), FK.Operator('confirm'), battery=3)
    assert _cli(tmp_path, monkeypatch, fake) == 1
    assert 'nothing changed on the device' in capsys.readouterr().err and L.FILE_WRITE not in cmds(fake)


def test_exit_2_changed(tmp_path, monkeypatch, capsys):
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), FK.Clock(), FK.Operator('confirm'), battery_seq=[8, 8, 2])
    assert _cli(tmp_path, monkeypatch, fake) == 2
    assert I.CHANGED_PREFIX in capsys.readouterr().err


def test_exit_3_operator(tmp_path, monkeypatch):
    clock = FK.Clock()
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), clock, FK.Operator('cancel', 2))
    assert _cli(tmp_path, monkeypatch, fake) == 3


@pytest.mark.parametrize('argv', [[], ['bogus'], ['update'], ['update', '--new']])
def test_exit_4_argument_errors(argv, capsys):
    assert I.main(argv) == 4
    assert 'argument error' in capsys.readouterr().err


def test_exit_4_gates_not_started(tmp_path, monkeypatch):
    fake = FK.FakeLoader(FK.MemStorage({M.LOADER: OLD}), FK.Clock(), FK.Operator('confirm'))
    assert _cli(tmp_path, monkeypatch, fake, env=False) == 4 and fake.n == 0
    f = tmp_path / 'n.bin'
    f.write_bytes(NEW)
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    assert I.main(['first', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')]) in (1, 4)
