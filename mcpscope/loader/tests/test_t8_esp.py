"""T8 (loader 3.1.0, change note Ч-050; T8 specification M9): ESP_NET_SET op 4 (admin password of the ESP module), ESP_FACTORY_RESET with
its question, the direct read of the frame 11 reply — the real loader code (src/proto.c, src/ldr_esp.c) against the real code of ESP
module 0.16.0 (esp/main/cfg_logic.c, auth_logic.c) behind the reply window model (host/esp_mod.c). The screen part of the question is
a model here (host/esp_host.c); the real one is tested in test_t8_screen.py.
What is checked: the password is wiped on every exit; frame 11 op 5 never leaves without the confirmation; a module older than 0.16.0
gets "not supported"; BUSY_OTHER is a refusal that says "try again"; the commands of 3.0.0 give what they gave; NOR is not touched
while the reply window is open (S-7, the H_C7 counter)."""
import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'host'))
import espmodel as E  # noqa: E402
from espmodel import Esp  # noqa: E402

PW = b'New-Admin#Pass-4711'               # 8…63 bytes 0x21…0x7E
AP = b'own access point 55'               # a valid access-point password (spaces are allowed there)
HOME = b'HomeNet-5G'
SETUP = b'dpos-first-setup'               # the published first-setup password
D_UNSUPPORTED, D_BUSY_OTHER, D_STATE, D_BAD_ARG_MOD, D_BUSY_UPDATE, D_BUSY_FPGA = 28, 0x0102, 0x010B, 0x010F, 0x0113, 0x0101


@pytest.fixture
def e():
    x = Esp()
    yield x
    assert x.get(E.H_C7) == 0, 'S-7: the ESP module reply window is open where the loader could access NOR (place %d)' % \
        x.get(E.H_C7_WHERE)


def admin(e, pw=PW, **kw):
    return e.cmd(E.C_ESP_NET_SET, Esp.net(4, b'', pw, **kw))


def op11(e, op):
    return e.mod(E.S_OP11X + op)


def clean(e, pw=PW):
    """No copy of the password in any buffer of the loader, and the copies outside ldr_esp.c were wiped."""
    assert e.scan(pw) == 0, 'password left in loader buffers: mask %#x' % e.scan(pw)
    assert e.get(E.H_WIPES) >= 1


# ====================================================================== ESP_NET_SET op 4
def test_admin_pass_first_time_ok(e):
    """NEVER SET UP with an access-point password stored: op 4 completes the setup; "admin password stored" goes 0 -> 1."""
    e.module(E.AUTH_NEVER_SET_UP, ap=AP)
    st, d, det, text = admin(e)
    assert st == E.OK, (det, text)
    c = Esp.dsc(d)
    assert c['flags'] & E.CF_ADMIN and c['flags'] & E.CF_CHANGED and c['flags'] & E.CF_NEVER
    assert e.nv(b'espcfg', b'admin_pass') == PW and op11(e, 4) == 1
    assert PW not in d
    clean(e)


def test_admin_pass_changed_on_a_set_up_module(e):
    """The forgotten-password case: SET UP, the password is replaced. Proof without a direct reply — "changed since the start"
    0 -> 1. A second change before the restart is stored too, but DSC1 cannot show it: detail 24, not "done"."""
    e.module(E.AUTH_SET_UP, home=HOME, ap=AP)
    assert e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    st, d, det, text = admin(e)
    assert st == E.OK, (det, text)
    assert e.nv(b'espcfg', b'admin_pass') == PW
    clean(e)
    pw2 = b'Second-One!99'
    st, _, det, text = admin(e, pw2)
    assert (st, det) == (E.E_STATE, 24) and 'not visible' in text
    assert e.nv(b'espcfg', b'admin_pass') == pw2 and op11(e, 4) == 2
    clean(e, pw2)


def test_admin_pass_direct_reply_when_the_write_is_fast(e):
    """A write that ends within 2 ms is answered directly: OK from the module's own result, also when the flags show nothing new."""
    e.module(E.AUTH_SET_UP, ap=AP)
    e.delay(11, 4, 300)
    assert admin(e)[0] == E.OK
    st, d, _, _ = admin(e, b'Another-One#5')                      # "changed" is already 1: only the direct reply can say OK
    assert st == E.OK and Esp.dsc(d)['op'] == 4 and Esp.dsc(d)['result'] == 0
    assert e.nv(b'espcfg', b'admin_pass') == b'Another-One#5'


@pytest.mark.parametrize('pw,kw', [
    (b'1234567', {}), (b'a' * 64, {}), (b'with space1', {}), (b'tab\x09tab123', {}), (b'del\x7fdel123', {}), (b'high\x80bit12', {}),
    (b'nul\x00nul1234', {}), (PW, dict(sl=33)), (PW, dict(pl=65))])
def test_admin_pass_refused_before_any_frame(e, pw, kw):
    """The loader checks what the module checks in frame 11 (8…63 bytes 0x21…0x7E): detail 17, nothing sent."""
    e.module(E.AUTH_SET_UP, ap=AP)
    st, _, det, _ = admin(e, pw, **kw)
    assert (st, det) == (E.E_BAD_ARG, 17)
    assert e.mod(E.S_TX) == 0 and e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    clean(e, pw[:8])


@pytest.mark.parametrize('pw,ap', [(SETUP, AP), (b'Same-For-Both#1', b'Same-For-Both#1')])
def test_admin_pass_the_module_takes_is_not_refused_by_the_loader(e, pw, ap):
    """FRAMES 1.7 §4: the published first-setup password and a password equal to the access-point one are the user's choice. The
    loader passes them, the module stores them."""
    e.module(E.AUTH_SET_UP, ap=ap)
    st, _, det, text = admin(e, pw)
    assert st == E.OK, (det, text)
    assert e.nv(b'espcfg', b'admin_pass') == pw
    clean(e, pw)


def test_admin_pass_op_not_1_2_4_still_refused(e):
    for op in (0, 3, 5, 6):
        st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(op, b'', PW))
        assert (st, det) == (E.E_BAD_ARG, 17), op
    assert e.mod(E.S_TX) == 0


def test_admin_pass_old_module_not_supported(e):
    """A module older than 0.16.0 answers BAD_ARG to op 4 and shows none of the flags 7…9."""
    st, _, det, text = admin(e)                                   # the default model module: frame 11 as 0.15.x
    assert (st, det) == (E.E_UNSUPPORTED_, D_UNSUPPORTED)
    assert 'not supported by this module firmware' in text
    assert op11(e, 4) == 1 and e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    clean(e)


def test_admin_pass_value_refused_by_a_0160_module_is_not_unsupported(e):
    """BAD_ARG from 0.16.0 is a refusal of the value. 0.16.0 as it is refuses no value the loader lets through (the rule "equal to
    the access-point password" was removed, FRAMES 1.7 §4): the model module is told to refuse (M_PASS_REFUSE)."""
    e.module(E.AUTH_SET_UP, ap=AP)
    e.mod_cfg(E.M_PASS_REFUSE, 1)
    st, _, det, text = admin(e)
    assert (st, det) == (E.E_BAD_ARG, D_BAD_ARG_MOD) and 'BAD_ARG' in text
    assert e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    clean(e)


def test_admin_pass_never_set_up_without_ap_pass_is_state(e):
    e.module(E.AUTH_NEVER_SET_UP)
    st, _, det, text = admin(e)
    assert (st, det) == (E.E_STATE, D_STATE) and text == 'STATE: set the access-point password first (op 2)'
    assert e.nv(b'espcfg', b'admin_pass') is None
    clean(e)


def test_after_a_reset_before_the_restart(e):
    """Return 2 of A2: after op 5 the module stays SET UP until its restart with nothing stored. The admin password without an
    access-point password — STATE "set the access-point password first"; a home network — STATE "restart the module first".
    With the access-point password set first the admin password is taken."""
    set_up(e)
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE
    st, _, det, text = admin(e)
    assert (st, det, text) == (E.E_STATE, D_STATE, 'STATE: set the access-point password first (op 2)')
    st, _, det, text = e.cmd(E.C_ESP_NET_SET, Esp.net(1, HOME, PW))
    assert (st, det, text) == (E.E_STATE, D_STATE, 'STATE: restart the module first (it was reset)')
    assert keys(e) == [None] * 4
    clean(e)
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', AP))[0] == E.OK
    assert admin(e)[0] == E.OK and e.nv(b'espcfg', b'admin_pass') == PW


def test_home_network_on_a_never_set_up_module_names_the_passwords(e):
    e.module(E.AUTH_NEVER_SET_UP)
    st, _, det, text = e.cmd(E.C_ESP_NET_SET, Esp.net(1, HOME, PW))
    assert (st, det, text) == (E.E_STATE, D_STATE, 'STATE: set the module passwords first (op 2, op 4)')


def test_confirm_of_a_locked_trial_is_refused_with_the_reason(e):
    """Return 2 of A2: a trial firmware that started LOCKED is not confirmed (frame 10 op 3 would answer STATE). The loader sees
    flag 9 in DSC1 and sends no confirm frame; detail 29 names the reason. A second try gives the same and sends nothing."""
    e.module(E.AUTH_LOCKED, home=HOME)
    e.mod_cfg(E.M_PENDING, 1)
    for _ in range(2):
        st, _, det, text = e.cmd(E.C_ESP_FW_CONFIRM)
        assert (st, det) == (E.E_STATE, 29) and 'LOCKED' in text and 'returns in 300 s' in text
    assert e.mod(E.S_OP10 + 3) == 0 and e.mod(E.S_PENDING) == 1


def test_confirm_of_a_set_up_trial_and_of_an_old_module_as_before(e):
    for v0160 in (1, 0):
        e.module(E.AUTH_SET_UP, home=HOME, ap=AP, v0160=v0160)
        e.mod_cfg(E.M_PENDING, 1)
        assert e.cmd(E.C_ESP_FW_CONFIRM)[0] == E.OK and e.mod(E.S_PENDING) == 0


def test_confirm_of_a_never_set_up_trial_passes(e):
    """First setup of a fitted module straight from 0.15.0 (change note Ч-050 §9): the trial firmware starts NEVER SET UP. The loader
    refuses only a LOCKED trial; this one is confirmed by frame 10 op 3."""
    e.module(E.AUTH_NEVER_SET_UP)
    e.mod_cfg(E.M_PENDING, 1)
    assert e.cmd(E.C_ESP_FW_CONFIRM)[0] == E.OK and e.mod(E.S_PENDING) == 0 and e.mod(E.S_OP10 + 3) == 1


def test_locked_module_refuses_confirm_itself(e):
    """The model of the module rule (upd_esp.c): if the loader could not read DSC1, the confirm frame goes out and changes nothing —
    the firmware stays on trial, the PC gets "not verified" (as 3.0.0)."""
    e.module(E.AUTH_LOCKED, home=HOME)
    e.mod_cfg(E.M_PENDING, 1)
    e.L.mod_deaf_range(e.mod(E.S_TX) + 3, e.mod(E.S_TX) + 12)      # DSU1 is read; the three DSC1 tries get no answer
    st, _, det, _ = e.cmd(E.C_ESP_FW_CONFIRM)
    assert (st, det) == (E.E_STATE, 24) and e.mod(E.S_OP10 + 3) == 1 and e.mod(E.S_PENDING) == 1


@pytest.mark.parametrize('what', ['admin', 'home', 'ap', 'forget'])
def test_busy_other_says_try_again(e, what):
    """Another settings request holds the lock of the module (HTTP): BUSY_OTHER, nothing written, the text says to repeat."""
    e.module(E.AUTH_SET_UP, home=HOME, ap=AP)
    e.mod_cfg(E.M_CFG_LOCK, 1)
    st, _, det, text = {'admin': lambda: admin(e), 'home': lambda: e.cmd(E.C_ESP_NET_SET, Esp.net(1, b'Other', PW)),
                        'ap': lambda: e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', PW)), 'forget': lambda: e.cmd(E.C_ESP_NET_FORGET)}[what]()
    assert (st, det) == (E.E_BUSY, D_BUSY_OTHER)
    assert 'BUSY_OTHER' in text and 'try again' in text
    assert e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN and e.nv(b'espcfg', b'ap_pass') == AP and e.nv(b'wifi', b'ssid') == HOME
    if what != 'forget':
        clean(e)
    e.mod_cfg(E.M_CFG_LOCK, 0)                                    # the same command again goes through
    if what == 'admin':
        assert admin(e)[0] == E.OK and e.nv(b'espcfg', b'admin_pass') == PW


def test_admin_pass_write_error_is_not_done(e):
    e.module(E.AUTH_SET_UP, ap=AP)
    e.mod_cfg(E.M_NVS_FAIL, 1)
    st, _, det, _ = admin(e)
    assert (st, det) == (E.E_STATE, 23)
    assert e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    clean(e)


def test_admin_pass_silent_module(e):
    e.module(E.AUTH_SET_UP, ap=AP)
    e.mod_cfg(E.M_SILENT, 1)
    st, _, det, _ = admin(e)
    assert (st, det) == (E.E_STATE, 16) and op11(e, 4) == 0
    clean(e)
    e.mod_cfg(E.M_SILENT, 0)
    e.mod_cfg(E.M_SILENT_FROM_TX, e.mod(E.S_TX) + 7)              # DSU1 and DSC1 are read (2 x 3 transmissions), the frame goes out, then silence
    t0 = e.now()
    st, _, det, _ = admin(e)
    assert (st, det) == (E.E_STATE, 24)
    assert e.now() - t0 >= 3025 and e.get(E.H_OPEN) == 0          # S-7: the window is waited out
    clean(e)


def test_admin_pass_busy_module_refused_before_the_frame(e):
    e.module(E.AUTH_SET_UP, ap=AP)
    e.mod_cfg(E.M_PENDING, 1)
    assert admin(e)[:3:2] == (E.E_BUSY, D_BUSY_UPDATE)
    e.mod_cfg(E.M_PENDING, 0)
    e.mod_cfg(E.M_FPGA, 1)
    assert admin(e)[:3:2] == (E.E_BUSY, D_BUSY_FPGA)
    assert op11(e, 4) == 0 and e.nv(b'espcfg', b'admin_pass') == E.MODEL_ADMIN
    clean(e)


@pytest.mark.parametrize('case', ['ok', 'old', 'lock', 'silent', 'factory', 'busy', 'question', 'nvs', 'bad_len', 'bad_crc'])
def test_admin_pass_wiped_on_every_exit(e, case):
    e.module(E.AUTH_SET_UP, ap=AP, v0160=0 if case == 'old' else 1)
    if case == 'lock':
        e.mod_cfg(E.M_CFG_LOCK, 1)
    if case == 'silent':
        e.mod_cfg(E.M_SILENT, 1)
    if case == 'nvs':
        e.mod_cfg(E.M_NVS_FAIL, 1)
    e.env(mode=E.LDR_FACTORY if case == 'factory' else E.LDR_MENU, busy=case == 'busy', upd_q=case == 'question')
    if case == 'bad_len':
        st, _, det, text = e.cmd(E.C_ESP_NET_SET, Esp.net(4, b'', PW) + b'\0')
    elif case == 'bad_crc':
        f = bytearray(E.frame(E.C_ESP_NET_SET, Esp.net(4, b'', PW), 7))
        f[-1] ^= 0x55
        text = e.feed_raw(bytes(f)).decode('latin1')
        st = None
    else:
        st, _, det, text = admin(e)
    assert (st == E.OK) == (case == 'ok')
    assert PW.decode() not in text
    clean(e)


def test_old_ops_refusal_read_directly(e):
    """Op 2 that the module answers BAD_ARG (M_PASS_REFUSE: 0.16.0 as it is has no such rule left). 3.0.0 could only say "result
    not visible" (detail 24) when a password was already stored — and the PC took the old one for replaced."""
    e.module(E.AUTH_SET_UP, ap=AP)
    e.mod_cfg(E.M_PASS_REFUSE, 1)
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', PW))
    assert (st, det) == (E.E_BAD_ARG, D_BAD_ARG_MOD)
    assert e.nv(b'espcfg', b'ap_pass') == AP
    e.mod_cfg(E.M_PASS_REFUSE, 0)
    e.module(E.AUTH_NEVER_SET_UP)                                 # op 1 would make the module LOCKED: STATE
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(1, HOME, PW))
    assert (st, det) == (E.E_STATE, D_STATE) and e.nv(b'wifi', b'ssid') is None


def test_state_passes_the_new_flags(e):
    """ESP_STATE carries DSC1 as it came: flags 7 (admin password stored), 8 (NEVER SET UP), 9 (LOCKED)."""
    for state, home, want in ((E.AUTH_SET_UP, HOME, E.CF_ADMIN), (E.AUTH_NEVER_SET_UP, None, E.CF_NEVER), (E.AUTH_LOCKED, HOME, E.CF_LOCKED)):
        e.module(state, home=home)
        st, d, _, _ = e.cmd(E.C_ESP_STATE)
        assert st == E.OK and Esp.dsc(d[152:224])['flags'] & (E.CF_ADMIN | E.CF_NEVER | E.CF_LOCKED) == want


# ====================================================================== ESP_FACTORY_RESET
def keys(e):
    return [e.nv(b'wifi', b'ssid'), e.nv(b'wifi', b'pass'), e.nv(b'espcfg', b'admin_pass'), e.nv(b'espcfg', b'ap_pass')]


def set_up(e, **kw):
    e.module(E.AUTH_SET_UP, home=HOME, ap=AP, **kw)
    e.L.mod_nv_set(b'wifi', b'pass', b'home-password-1')
    e.L.mod_nv_set(b'fan', b'pct', b'40')
    e.L.mod_start(1)


def ask(e):
    st, d, det, text = e.cmd(E.C_ESP_FACTORY_RESET)
    assert st == E.OK, (det, text)
    return Esp.rst(d)


def stat(e):
    st, d, _, _ = e.cmd(E.C_ESP_FACTORY_RESET_STAT)
    assert st == E.OK
    return Esp.rst(d)


def test_reset_request_only_asks(e):
    set_up(e)
    b = ask(e)
    assert b['state'] == E.RQ_WAIT and b['ch'] == E.CH_USB and b['secs'] == 60 and b['dsc']['flags'] & E.CF_ADMIN
    assert e.L.h_rst_posts() == 1 and op11(e, 5) == 0 and None not in keys(e)
    # a question is on the screen: writes are "busy", the two readers and the STAT answer
    for c, p in ((E.C_ESP_NET_SET, Esp.net(4, b'', PW)), (E.C_ESP_NET_FORGET, b''), (E.C_ESP_RESTART, b''), (E.C_ESP_FACTORY_RESET, b'')):
        assert e.cmd(c, p)[:3:2] == (E.E_BUSY, 2), hex(c)
    assert e.cmd(E.C_ESP_STATE)[0] == E.OK and stat(e)['state'] == E.RQ_WAIT
    e.menu(5000)                                                  # time passes, the menu polls nothing and sends nothing
    assert op11(e, 5) == 0 and None not in keys(e)


def test_reset_confirmed_erases_and_reports(e):
    set_up(e)
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE
    assert keys(e) == [None] * 4 and e.nv(b'fan', b'pct') == b'40' and op11(e, 5) == 1
    b = stat(e)
    assert b['state'] == E.RQ_DONE and b['flags'] == E.RQF_DSC1 | E.RQF_AFTER
    assert not b['dsc']['flags'] & (E.CF_HOME | E.CF_AP_SET | E.CF_ADMIN)
    assert e.cmd(E.C_ESP_RESTART)[1:3] != (b'', 2)                # the question is gone: the PC can restart the module


def test_reset_not_sent_without_confirmation(e):
    set_up(e)
    assert e.rst_send_only() == E.RQ_NONE                         # no request at all
    ask(e)
    assert e.rst_send_only() == E.RQ_WAIT                         # asked, not confirmed
    assert op11(e, 5) == 0 and None not in keys(e)


@pytest.mark.parametrize('how', [E.RQ_DECLINED, E.RQ_TIMEOUT])
def test_reset_declined_or_unanswered_sends_nothing_and_waits_60_s(e, how):
    set_up(e)
    ask(e)
    tx = e.mod(E.S_TX)
    e.rst_refused(how)
    assert stat(e)['state'] == how and e.mod(E.S_TX) == tx and None not in keys(e)
    assert e.rst_send_only() == how and op11(e, 5) == 0           # a late "send" does nothing
    assert e.cmd(E.C_ESP_FACTORY_RESET)[:3:2] == (E.E_STATE, 3)
    e.wait_ms(60000)
    assert ask(e)['state'] == E.RQ_WAIT


def test_reset_old_module_not_supported(e):
    set_up(e, v0160=0)
    ask(e)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    b = stat(e)
    assert (b['state'], b['reason']) == (E.RQ_FAIL_MODULE, 15) and None not in keys(e)


def test_reset_busy_other_changes_nothing(e):
    set_up(e)
    ask(e)
    e.mod_cfg(E.M_CFG_LOCK, 1)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    assert stat(e)['reason'] == 2 and None not in keys(e)


def test_reset_by_state_when_the_reply_is_late(e):
    """The erase takes tens of ms: no direct reply. Stored before and gone after — done; still stored — failed, reason 255."""
    set_up(e)
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE and stat(e)['reason'] == 0
    e.wait_ms(60000)
    set_up(e)
    ask(e)
    e.mod_cfg(E.M_NVS_FAIL, 1)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    assert stat(e)['reason'] == 255 and None not in keys(e)


def test_reset_of_a_clean_module_is_answered_directly(e):
    """NEVER SET UP with nothing stored: nothing to erase, the module answers at once — done by its own word."""
    e.module(E.AUTH_NEVER_SET_UP)
    e.delay(11, 5, 100)
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE


def test_reset_without_storage_formats(e):
    """LOCKED because the storage could not be initialised: op 5 formats the partition."""
    set_up(e)
    e.L.mod_start(0)
    assert e.mod(E.S_AUTH_STATE) == E.AUTH_LOCKED
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE and e.mod(E.S_NVS_FORMATS) == 1 and keys(e) == [None] * 4


def test_reset_refusals_at_the_request(e):
    set_up(e)
    assert e.cmd(E.C_ESP_FACTORY_RESET, b'x')[:3:2] == (E.E_BAD_LEN, 17)
    assert e.cmd(E.C_ESP_FACTORY_RESET_STAT, b'x')[:3:2] == (E.E_BAD_LEN, 17)
    assert e.mod(E.S_TX) == 0
    e.mod_cfg(E.M_PENDING, 1)
    assert e.cmd(E.C_ESP_FACTORY_RESET)[:3:2] == (E.E_BUSY, D_BUSY_UPDATE)
    e.mod_cfg(E.M_PENDING, 0)
    e.mod_cfg(E.M_FPGA, 1)
    assert e.cmd(E.C_ESP_FACTORY_RESET)[:3:2] == (E.E_BUSY, D_BUSY_FPGA)
    e.mod_cfg(E.M_FPGA, 0)
    e.L.h_q_refuse_post(1)                                        # the screen is taken by another question
    assert e.cmd(E.C_ESP_FACTORY_RESET)[:3:2] == (E.E_BUSY, 2)
    e.L.h_q_refuse_post(0)
    e.mod_cfg(E.M_SILENT, 1)
    assert e.cmd(E.C_ESP_FACTORY_RESET)[:3:2] == (E.E_STATE, 16)
    assert stat(e)['state'] == E.RQ_NONE and e.L.h_rst_posts() == 0 and op11(e, 5) == 0


@pytest.mark.parametrize('cmd', [E.C_ESP_FACTORY_RESET, E.C_ESP_FACTORY_RESET_STAT])
def test_reset_admission(e, cmd):
    e.env(mode=E.LDR_FACTORY)
    assert e.cmd(cmd)[:3:2] == (E.E_STATE, 1)
    e.env(busy=1)
    assert e.cmd(cmd)[:3:2] == (E.E_BUSY, 2)
    e.env(upd_q=1)                                                # another question on the screen: the request is "busy", the STAT reads
    st, _, det, _ = e.cmd(cmd)
    assert (st, det) == ((E.E_BUSY, 2) if cmd == E.C_ESP_FACTORY_RESET else (E.OK, 0))
    assert e.mod(E.S_TX) == 0


@pytest.mark.parametrize('what,reason', [('factory', 1), ('busy', 2), ('silent', 16)])
def test_reset_conditions_checked_again_after_the_confirmation(e, what, reason):
    set_up(e)
    ask(e)
    if what == 'silent':
        e.mod_cfg(E.M_SILENT, 1)
    else:
        e.env(mode=E.LDR_FACTORY if what == 'factory' else E.LDR_MENU, busy=what == 'busy')
    assert e.rst_confirm() == E.RQ_FAIL_COND
    e.env()
    e.mod_cfg(E.M_SILENT, 0)
    assert stat(e)['reason'] == reason and op11(e, 5) == 0 and None not in keys(e)


def test_reset_module_busy_after_the_confirmation(e):
    set_up(e)
    ask(e)
    e.mod_cfg(E.M_PENDING, 1)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    e.mod_cfg(E.M_PENDING, 0)
    assert stat(e)['reason'] == 19 and op11(e, 5) == 0 and None not in keys(e)


def test_reset_answer_lost_is_unverified_and_the_window_is_waited_out(e):
    set_up(e)
    ask(e)
    e.mod_cfg(E.M_SILENT_FROM_TX, e.mod(E.S_TX) + 7)              # DSU1, DSC1 (2 x 3 transmissions), the frame; then silence
    t0 = e.now()
    assert e.rst_confirm() == E.RQ_UNVERIFIED
    assert e.now() - t0 >= 3025 and e.get(E.H_OPEN) == 0


def test_reset_question_blocks_the_module_update_question(e):
    """One question at a time: with the reset question on the screen an image that came over Wi-Fi does not ask."""
    set_up(e)
    ask(e)
    img = E.esp_image(9000, seed=4)
    e.http_image(img)
    e.menu(3000)
    assert e.get(E.H_Q_POSTS) == 0 and e.get(E.H_EQ_STATE) == E.EQ_NONE


def test_get_info_bit22_and_codes_in_source():
    src = open(os.path.join(E.SRC, 'loader.c'), encoding='utf-8').read()
    h = open(os.path.join(E.SRC, 'ldr_esp.h'), encoding='utf-8').read()
    assert 'CAPS_KEY_RELEASE | CAPS_ESP_SETUP);' in src and '#define CAPS_ESP_SETUP   (1u << 22)' in h
    assert '#define C_ESP_FACTORY_RESET      0x053B' in h and '#define C_ESP_FACTORY_RESET_STAT 0x053C' in h
    assert struct.calcsize('<8B72s') == 80 and '#define ESP_RST_LEN    80u' in h


# ====================================================================== return 1 of A5 (N-2)
def after_reset_same_password(run_ver):
    """Reset, no restart, then op 2 and an op 4 that the module answers BAD_ARG (M_PASS_REFUSE) while none of the flags 7…9 is set."""
    x = Esp(run_ver=run_ver)
    set_up(x)
    ask(x)
    assert x.rst_confirm() == E.RQ_DONE
    one = b'One-For-Both#77'
    assert x.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', one))[0] == E.OK
    st, d, _, _ = x.cmd(E.C_ESP_STATE)
    assert not Esp.dsc(d[152:224])['flags'] & (E.CF_ADMIN | E.CF_NEVER | E.CF_LOCKED)
    x.mod_cfg(E.M_PASS_REFUSE, 1)
    r = admin(x, one)
    assert x.nv(b'espcfg', b'admin_pass') is None and x.scan(one) == 0 and x.get(E.H_C7) == 0
    return r


def test_bad_arg_after_reset_is_not_reported_as_an_old_module():
    st, _, det, text = after_reset_same_password(b'0.16.0')
    assert (st, det, text) == (E.E_BAD_ARG, D_BAD_ARG_MOD, 'BAD_ARG')
    st, _, det, text = after_reset_same_password(b'1.2.3-rc1')
    assert (st, det) == (E.E_BAD_ARG, D_BAD_ARG_MOD)


def test_bad_arg_with_an_unreadable_version_says_both_reasons():
    st, _, det, text = after_reset_same_password(b'dev-build')
    assert (st, det) == (E.E_UNSUPPORTED_, D_UNSUPPORTED) and 'older than 0.16.0, or it refused the value' in text


@pytest.mark.parametrize('ver', [b'0.15.1', b'0.9.99', b'0.15.0-x'])
def test_old_module_by_version_is_not_supported(ver):
    x = Esp(run_ver=ver)
    st, _, det, text = admin(x)
    assert (st, det) == (E.E_UNSUPPORTED_, D_UNSUPPORTED) and 'needs 0.16.0 or newer' in text


def test_memread_list_has_the_reset_record():
    """Return 1 of A5 (N-1): rq holds DSC1 with the home network name — MEM_READ over USB must not give it. The built image is
    checked by tests/test_rev_l4r1.py (L4R1_REF = a build folder with loader.nmS and loader.bin)."""
    src = open(os.path.join(E.SRC, 'ldr_wifi_dev.c'), encoding='utf-8').read()
    deny = src[src.index('static const struct mr_area mr_deny[] = {'):src.index('static int wl_overlap')]
    assert '{ &rq, sizeof rq },' in deny and '{ es_cfg_old, sizeof es_cfg_old },' in deny


# ====================================================================== a module set up without a password (change note Ч-049 §7)
CF_NO_LOGIN, CF_OPEN_AP = 1 << 10, 1 << 11


def test_module_without_a_login_state_confirm_and_admin_password(e):
    """Such a module shows none of the flags 7…9. ESP_STATE passes the flags 10, 11 untouched; its trial firmware is confirmed; an
    admin password given later is stored, proved by flag 7 going 0 -> 1, and replaces the stored choice."""
    e.module(E.AUTH_SET_UP, home=HOME, login=False)
    st, d, _, _ = e.cmd(E.C_ESP_STATE)
    f = Esp.dsc(d[152:224])['flags']
    assert st == E.OK and f & (CF_NO_LOGIN | CF_OPEN_AP) == CF_NO_LOGIN | CF_OPEN_AP and not f & (E.CF_ADMIN | E.CF_NEVER | E.CF_LOCKED)
    e.mod_cfg(E.M_PENDING, 1)
    assert e.cmd(E.C_ESP_FW_CONFIRM)[0] == E.OK and e.mod(E.S_PENDING) == 0
    st, _, det, text = admin(e)
    assert st == E.OK, (det, text)
    assert e.nv(b'espcfg', b'admin_pass') == PW and e.nv(b'espcfg', b'admin_none') is None
    clean(e)


@pytest.mark.parametrize('home', [HOME, None])
def test_reset_of_a_module_without_a_login(e, home):
    """The reset erases the stored choices as well, and they count as "stored": with no home network such a module shows none of
    the flags 0, 1, 7, and the reset is proved by the flags 10, 11 going away."""
    e.module(E.AUTH_SET_UP, home=home, login=False)
    ask(e)
    assert e.rst_confirm() == E.RQ_DONE
    assert e.nv(b'espcfg', b'admin_none') is None and e.nv(b'espcfg', b'ap_none') is None and e.nv(b'wifi', b'ssid') is None
    r = stat(e)
    assert r['flags'] & 3 == 3 and not r['dsc']['flags'] & (CF_NO_LOGIN | CF_OPEN_AP | E.CF_HOME | E.CF_AP_SET | E.CF_ADMIN)


def test_reset_that_leaves_the_stored_choices_is_not_done(e):
    """The storage refuses the erase and the module holds nothing but the choices "no login" and "open access point": still stored,
    so the reset failed (reason 255) — not "sent, not verified"."""
    e.module(E.AUTH_SET_UP, login=False)
    ask(e)
    e.mod_cfg(E.M_NVS_FAIL, 1)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    assert stat(e)['reason'] == 255 and e.nv(b'espcfg', b'admin_none') == b'yes' and e.nv(b'espcfg', b'ap_none') == b'yes'


def test_reset_that_leaves_only_the_open_access_point_choice_is_not_done(e):
    """A login and an open access point; the reply to the reset is late and the last erase (the choice "open access point") fails.
    Flag 11 alone is left: still stored — failed, not "done". (Flag 10 is never left alone: the module erases it before the
    access-point keys, and a module without a login always has flag 1 or flag 11 beside it.)"""
    e.module(E.AUTH_SET_UP, open_ap=True)
    ask(e)
    e.mod_cfg(E.M_ERASE_FAIL_AP_NONE, 1)
    assert e.rst_confirm() == E.RQ_FAIL_MODULE
    r = stat(e)
    assert r['reason'] == 255 and r['dsc']['flags'] & (E.CF_HOME | E.CF_AP_SET | E.CF_ADMIN | CF_NO_LOGIN | CF_OPEN_AP) == CF_OPEN_AP
