"""L4-B: the key is pressed after a failed FPGA design load — the error goes to whoever launched (Ch-008; ESP module frame protocol).
The real loader code: launch (src/ldr_apps.c), write and question (src/ldr_key.c, ldr_ask.c, ldr_q.c), channel (src/ldr_esp.c:
ESP_KEY_RELEASE, ESP_STATE) — against the ESP module model host/esp_mod.c (the real upd_logic.c, cfg_logic.c; frame 10 op 6 — a model
per the 0.15.0 code upd_esp.c:274-283, M_V0150). FPGA design load with frames 7/8 — the host/l3a stub (preset outcomes), its result
is passed to the ESP module (key, word 10, pin 6). An ESP module older than 0.15.0 — without M_V0150: op 6 goes to the real upd_frame10 → BAD_ARG.
"""
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l4b'))
import keymodel as K  # noqa: E402

A = K.A
OK, E_BAD_LEN, E_UNKNOWN_CMD, E_BAD_ARG, E_UNSUPPORTED, E_BUSY, E_STATE = 0, 2, 3, 4, 5, 7, 8
FW = A.make_fw(8192, load=0x43800000, entry=0x40)
D1 = A.make_design(0x0000C401, 4096)
SRC = os.path.join(HERE, '..', 'src')
OK_XY, NO_XY = K.LM.OK_XY, K.LM.NO_XY                                      # the real layout: right key, left key
EP_NOW = 10

HELD = 'The power button does not work: the module keeps the power on.'
HELD_FPGA = HELD + ' Start an app with the FPGA mark or power off.'


def inf(designs=True):
    t = 'format=1\nname=MCP SCOPE\ntext=Oscilloscope for MCP\nversion=1.0\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW)
    if designs:
        t += 'design.FAST=FPGA/0000C401.FPG\ndesign_default=FAST\n' + A.sumline('FPGA/0000C401.FPG', D1)
    return t


def install(k, folder, designs=True):
    base = '/apps/' + folder
    k.mkdir(base)
    k.put(base + '/APP.BIN', FW)
    if designs:
        k.mkdir(base + '/FPGA')
        k.put(base + '/FPGA/0000C401.FPG', D1)
    k.put(base + '/APP.INF', inf(designs).encode())


@pytest.fixture
def k():
    d = K.KeyDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.reset()
    d.set_batt(7)
    d.set_now(1000)
    d.mod_reset()
    d.mod_cfg(K.M_V0150, 1)
    install(d, 'MCP')
    return d


def now(k):
    return k.L.ep_get(EP_NOW) & 0xffffffff


def start(k, folder='MCP', kind=''):
    return k.acmd(A.C_APP_START, folder.encode() + b'\0' + (kind.encode() + b'\0' if kind else b''))


def pc_fail(k, mode=A.E_FAIL_KEY):
    """Launch from the PC, the load failed, the key is pressed."""
    k.esp(mode)
    assert start(k)[0] == OK
    assert k.run_pending() == A.AL_KEY_HELD, k.msg()


def menu_fail(k, mode=A.E_FAIL_KEY):
    """Launch by touch (reason 1 — screen), the load failed, the key is pressed."""
    k.esp(mode)
    assert k.launch('MCP', '', 1) == A.AL_KEY_HELD, k.msg()


def run(k, ms, down=0, xy=(0, 0), step=16):
    t, end, conf = now(k), now(k) + ms, 0
    while t < end:
        t += step
        conf |= k.tick(t, down, xy)
    return conf


def tap(k, xy):
    t = now(k)
    k.tick(t + 16, 1, xy)
    k.tick(t + 32, 0, xy)
    k.tick(t + 48, 0, xy)          # next tick: the "power off" action (the "releasing" screen — the tick before it)


def shown(k):
    run(k, 1100)                   # the question is shown (the screen is free) and the first second has passed
    u = k.ui(now(k))
    assert u['q'] == 1 and u['title'] and u['dead'] == 0, u
    return u


def key_release(k):
    st, out, text, det = k.acmd(K.C_ESP_KEY_RELEASE)
    return st, out, text, det


def esp_state_dsf(k):
    st, out, text, _ = k.acmd(K.C_ESP_STATE)
    assert st == OK, text
    mask = struct.unpack_from('<I', out, 0)[0]
    return mask, struct.unpack_from('<10I', out, 252)


# ============================================================ launch from the PC: the error goes in the reply to the PC, the PC decides
@pytest.mark.parametrize('mode,stock', [(A.E_FAIL_KEY, 1), (A.E_FAIL_KEY_NOSTOCK, 0)])
def test_pc_failed_load_key_held_reported_to_pc(k, mode, stock):
    pc_fail(k, mode)
    s = k.key()
    assert (s['on'], s['origin'], s['q'], s['stock']) == (1, K.KO_PC, K.KQ_NONE, stock)
    assert k.status_detail() == A.AL_KEY_HELD and k.list_status() == 6       # GET_STATUS detail 13, APP_LIST status 6
    assert k.msg().startswith('KEY HELD: FPGA load') and k.jumped() is None
    assert k.ui(now(k)) == dict(q=0, held=HELD_FPGA, heldkey='Power off')      # the line with its key; no question (the PC launched)
    mask, dsf = esp_state_dsf(k)                                             # ESP_STATE: word 11 "key pressed" from the ESP module
    assert mask & 8 and dsf[9] == 1 and dsf[8] == stock and dsf[0] == 6
    run(k, 130000, step=500)                                                 # the loader decides nothing on its own
    assert k.mod(K.S_OP10 + 6) == 0 and k.mod(K.S_KEY) == 1 and k.key()['on'] == 1
    assert k.c7() == 0


def test_pc_retry_same_design_ok(k):
    pc_fail(k)
    k.esp(A.E_OK)
    assert start(k)[0] == OK                                                 # repeated APP_START — accepted
    r = k.run_pending()
    assert k.jumped() is not None, (r, k.msg())                              # jumped into the app
    assert 'D' in k.log() and k.key()['on'] == 0 and k.mod(K.S_KEY) == 0
    assert k.mod(K.S_OP10 + 6) == 0                                          # a repeat — not "release the key"


def test_pc_retry_fails_again(k):
    pc_fail(k)
    assert start(k)[0] == OK
    assert k.run_pending() == A.AL_KEY_HELD
    assert k.key()['on'] == 1 and k.status_detail() == A.AL_KEY_HELD and k.log().count('D') == 2


def test_pc_retry_refused_before_load_keeps_key(k):
    pc_fail(k)
    k.set_batt(4)                                                            # the load will not start (< 50 %)
    assert start(k)[0] == OK
    assert k.run_pending() == A.AL_KEY_HELD
    assert k.key()['on'] == 1 and 'battery 40%' in k.msg() and k.mod(K.S_KEY) == 1


def test_force_load_while_key_held_even_if_design_on_bus(k):
    """The FPGA design loaded but does not hold pin 6 (DONE, word 11 = 1): a repeat loads again rather than skipping step 3."""
    k.design(kind=A.AK_S9, running=0xC499)
    k.esp(A.E_KEY_HELD)
    assert start(k)[0] == OK and k.run_pending() == A.AL_KEY_HELD
    assert k.lock_pending() == 1 and k.key()['on'] == 1
    k.esp(A.E_OK)
    assert start(k)[0] == OK                                                 # "lock still set" does not stop the repeat
    k.run_pending()
    assert k.jumped() is not None and k.log().count('D') == 2 and k.lock_pending() == 0


def test_standard_and_app_without_design_refused_while_key_held(k):
    install(k, 'NODES', designs=False)
    pc_fail(k)
    st, _, text, det = k.acmd(A.C_APP_START, b'\0')
    assert (st, det) == (E_STATE, A.AL_KEY_HELD) and 'Standard refused' in text
    st, _, text, det = start(k, 'NODES')
    assert (st, det) == (E_STATE, A.AL_KEY_HELD), text
    assert k.key()['on'] == 1


def test_key_ms_zero_in_load(k):
    k.esp(A.E_OK)
    assert start(k)[0] == OK
    k.run_pending()
    assert k.key_ms() == 0                                                   # frame 8 LOAD: key deadline — 0


# ------------------------------------------------------------ 3.0.0: "Power off" in the line after a failed start from the PC
def tap_line(k):
    assert k.L.l4b_off_tap() == 1
    run(k, 48)


def test_pc_line_power_off_one_touch(k):
    pc_fail(k)
    tap_line(k)
    assert k.mod(K.S_OP10 + 6) == 1 and k.mod(K.S_POWER_OFF) == 1 and k.key()['on'] == 0 and k.c7() == 0


def test_pc_line_power_off_fails_then_pc_start(k):
    """A failed Power off: the line comes back, not the question - APP_START is not "busy" and starts the app."""
    k.mod_cfg(K.M_V0150, 0)                                                  # the module does not know op 6
    pc_fail(k)
    tap_line(k)
    s = k.key()
    assert (s['on'], s['origin'], s['q'], s['off_res']) == (1, K.KO_PC, K.KQ_NONE, K.KR_UNSUPPORTED) and k.mod(K.S_KEY) == 1
    assert k.ui(now(k)) == dict(q=0, held='Power off failed. ' + HELD, heldkey='Power off')
    k.esp(A.E_OK)
    assert start(k)[0] == OK
    k.run_pending()
    assert k.jumped() is not None and k.key()['on'] == 0


def test_pc_line_accepted_start_goes_before_power_off(k):
    """The PC has started again before the touch: the start goes on, the touch does not take the power away under it."""
    pc_fail(k)
    k.esp(A.E_OK)
    assert start(k)[0] == OK
    assert k.L.l4b_off_tap() == 0
    run(k, 100)
    assert k.mod(K.S_OP10 + 6) == 0
    k.run_pending()
    assert k.jumped() is not None


def test_pc_line_text_for_pc_unchanged(k):
    pc_fail(k)
    assert k.L.l4b_status_text() == b''                                      # only for "source unknown", as in 2.6.0


# ============================================================ launch by touch: the "retry / power off" question
def test_menu_question_texts_and_no_timeout(k):
    menu_fail(k)
    s = k.key()
    assert (s['on'], s['origin'], s['q']) == (1, K.KO_MENU, K.KQ_ASK) and k.key_line() == ''
    u = shown(k)
    assert u == dict(q=1, title='MCP SCOPE did not start', body='The FPGA design did not load.', warn='The power button does not work. Use Power off below.',
                     warnkind=1, left='Power off', right='Retry: hold 2 s', dead=0, hold=0)      # no countdown
    run(k, 125000, step=250)                                                 # silence is not a decision
    assert k.key()['q'] == K.KQ_ASK and k.mod(K.S_OP10 + 6) == 0 and k.mod(K.S_KEY) == 1
    st, _, _, _ = start(k)                                                   # while the question is up — APP_START gets "busy"
    assert st == E_BUSY


def test_menu_power_off_sends_op6(k):
    menu_fail(k)
    shown(k)
    tap(k, NO_XY)
    assert k.mod(K.S_OP10 + 6) == 1 and k.mod(K.S_KEY) == 0
    assert k.mod(K.S_POWER_OFF) == 1                                         # the key alone kept the device on — the device turns off
    assert k.key()['on'] == 0 and k.key()['q'] == K.KQ_NONE and k.c7() == 0


def test_menu_power_off_tap_in_first_second_ignored(k):
    menu_fail(k)
    run(k, 32)
    tap(k, NO_XY)
    assert k.mod(K.S_OP10 + 6) == 0 and k.key()['q'] == K.KQ_ASK


def test_menu_retry_ok(k):
    menu_fail(k)
    shown(k)
    assert run(k, 2100, down=1, xy=OK_XY) == 1                               # RETRY held for 2 s
    assert k.key()['q'] == K.KQ_RETRY
    assert k.ui(now(k)) == dict(q=1)                                         # no panel: the tile shows the start (loader.c)
    k.esp(A.E_OK)
    k.key_retry()                                                            # like loader.c run_menu
    assert k.jumped() is not None and k.key()['on'] == 0 and k.log().count('D') == 2
    assert k.mod(K.S_OP10 + 6) == 0


def test_menu_retry_fails_again_question_again(k):
    menu_fail(k)
    shown(k)
    assert run(k, 2100, down=1, xy=OK_XY) == 1
    assert k.key_retry() == A.AL_KEY_HELD
    assert k.key()['q'] == K.KQ_ASK and k.key()['origin'] == K.KO_MENU and k.log().count('D') == 2
    run(k, 600)                                                              # lifted; 0.5 s of a free screen before the question
    shown(k)


def test_menu_retry_needs_hold(k):
    menu_fail(k)
    shown(k)
    run(k, 1500, down=1, xy=OK_XY)
    run(k, 100)
    assert k.key()['q'] == K.KQ_ASK and k.key_retry() == 0xFFFF


# ============================================================ ESP_KEY_RELEASE 0x053A
def test_key_release_during_question_removes_it(k):
    menu_fail(k)
    shown(k)
    st, out, text, det = key_release(k)
    assert st == OK, text
    fl = struct.unpack_from('<I', out, 0)[0]
    assert len(out) == 192 and fl == 1 | 2 | 8                               # was "key pressed"; DSF1 read; the question removed
    assert struct.unpack_from('<I', out, 8)[0] == 0x31555344 and struct.unpack_from('<I', out, 16)[0] == 6
    assert k.key()['on'] == 0 and k.key()['q'] == K.KQ_NONE and k.ui(now(k))['q'] == 0
    assert k.mod(K.S_OP10 + 6) == 1 and k.mod(K.S_POWER_OFF) == 1 and k.c7() == 0
    assert k.msg() == 'FPGA design load failed; the module key is released now' and k.list_status() == 5


def test_key_release_without_question(k):
    pc_fail(k)
    st, out, text, _ = key_release(k)
    assert st == OK and struct.unpack_from('<I', out, 0)[0] == 1 | 2
    assert struct.unpack_from('<10I', out, 152)[9] == 0                      # word 11 after the command — key released
    assert k.key()['on'] == 0 and k.status_detail() == A.AL_ESP and k.key_line() == ''


def test_key_release_when_key_not_held(k):
    st, out, text, _ = key_release(k)
    assert st == OK and struct.unpack_from('<I', out, 0)[0] == 2
    assert k.mod(K.S_OP10 + 6) == 1 and k.mod(K.S_POWER_OFF) == 0 and k.mod(K.S_KEY_CMD_REL) == 0


def test_key_release_repeat_cached_and_again(k):
    pc_fail(k)
    assert key_release(k)[0] == OK
    assert key_release(k)[0] == OK                                           # a repeat — OK (ESP module: "a repeat is OK")
    assert k.mod(K.S_OP10 + 6) == 2 and k.mod(K.S_POWER_OFF) == 1


def test_key_release_old_module_clear_refusal(k):
    k.mod_cfg(K.M_V0150, 0)                                                  # ESP module older than 0.15.0: op 6 → BAD_ARG
    pc_fail(k)
    st, out, text, det = key_release(k)
    assert (st, det) == (E_UNSUPPORTED, 27) and '0.15.0' in text
    assert k.key()['on'] == 1 and k.mod(K.S_KEY) == 1 and k.c7() == 0


def test_menu_power_off_old_module_question_again(k):
    k.mod_cfg(K.M_V0150, 0)
    menu_fail(k)
    shown(k)
    tap(k, NO_XY)
    s = k.key()
    assert (s['on'], s['q'], s['off_res']) == (1, K.KQ_ASK, K.KR_UNSUPPORTED) and k.mod(K.S_KEY) == 1
    assert shown(k)['line'] == 'Power off failed: the module version is too old. Use Retry.'


@pytest.mark.parametrize('us', [1500, 3000, 25000, 400000])
def test_key_release_slow_module_c7(k, us):
    """Handling op 6 takes longer than the reply wait: repeats are harmless (the key is released once), the window (S-7) is not violated."""
    pc_fail(k)
    k.mod_delay(10, 6, us)
    st, _, text, det = key_release(k)
    assert st == OK or (st, det) == (E_STATE, 24), (st, det, text)
    assert k.mod(K.S_KEY) == 0 and k.mod(K.S_POWER_OFF) == 1 and k.c7() == 0


def test_key_release_module_silent(k):
    pc_fail(k)
    k.mod_cfg(1, 1)                                                          # M_SILENT
    st, _, text, det = key_release(k)
    assert (st, det) == (E_STATE, 24) and k.key()['on'] == 1 and k.c7() == 0


def test_key_release_factory_and_busy(k):
    k.set_mode(1)
    st, _, _, det = key_release(k)
    assert (st, det) == (E_STATE, 1) and k.mod(K.S_TX) == 0
    k.set_mode(0)
    k.set_other_busy(1)
    st, _, _, det = key_release(k)
    assert (st, det) == (E_BUSY, 2) and k.mod(K.S_TX) == 0
    k.set_other_busy(0)
    assert key_release(k, )[0] == OK
    st, _, _, _ = k.acmd(K.C_ESP_KEY_RELEASE, b'\0')
    assert st == E_BAD_LEN


def test_free_codes_after_053C(k):                 # 3.1.0: 0x053B, 0x053C — ESP_FACTORY_RESET and its STAT
    for c in range(0x053D, 0x0540):
        assert k.acmd(c)[0] == E_UNKNOWN_CMD


def test_get_info_bit21_and_codes_in_source():
    src = open(os.path.join(SRC, 'loader.c'), encoding='utf-8').read()
    h = open(os.path.join(SRC, 'ldr_esp.h'), encoding='utf-8').read()
    assert 'CAPS_ESP | CAPS_APP_DELETE |\n\t\t           CAPS_KEY_RELEASE' in src
    assert '#define CAPS_KEY_RELEASE (1u << 21)' in h and '#define C_ESP_KEY_RELEASE 0x053A' in h
    assert '#define C_ESP_LAST_USED  0x053C' in h
    a = open(os.path.join(SRC, 'ldr_apps.h'), encoding='utf-8').read()
    assert 'AL_LOCK_PENDING = 12, AL_KEY_HELD = 13' in a and '#define AE_KEY_MS         0u' in a
