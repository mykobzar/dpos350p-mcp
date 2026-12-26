"""Return 1 of L4-S — findings of the L4 review, checked on the REAL loader code.

S-1  MEM_READ over USB returns none of the exchange buffers: the IMAGE's ldr_memread_usb_ok function (ARM machine code, unicorn
     emulation) at the addresses and lengths of every .bss symbol from nm of the final build (ref/l4/int: loader.bin, loader.nmS);
     every .bss symbol is either an "exchange buffer" (refused) or a named "not an exchange buffer" (returned); a new unclassified
     symbol fails the test.
S-2  Menu entry (power-on, REBOOT, watchdog): the first poll is the "state" of frame 8 (DSF1); word 11 = 1 gives a "key held"
     record with source "unknown": a line and a POWER OFF button in the menu, GET_STATUS 13, APP_LIST 6, "Standard" and an app
     without an FPGA design are refused; cleared by ESP_KEY_RELEASE from the PC or by tapping the button; M-4 — cleared when DSF1
     says 0.
S-3  The run_menu gates — functions of src/ldr_menu.c in the model host/menu_host.c (the same unit as on the device): "retry"
     waits until the PC reply over Wi-Fi has been accepted by the ESP module; the wait is bounded by 5 s + 3025 ms; while it
     waits there is no L2 poll and no 0x6C lock poll; while the ESP module window is open, not a single frame; apps_lock_poll
     waits for a closed window.
M-1  Empty battery with the key held: do nothing (lb_decide -> LBD_KEY; No. 123).
M-3  "Release key" = OK, DSF1 not read after it: the record is cleared and marked (bit 4 of the reply, menu line).
M-5  A Wi-Fi parser rejection (ESP_NET_SET with a bad CRC) wipes the Wi-Fi copies, not the USB buffers.
In every model test: S-7 is 0."""
import os
import struct
import sys

import pytest
from conftest import M

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import menumodel as MM  # noqa: E402
import wifimodel as W  # noqa: E402
import espmodel as EM  # noqa: E402

K = MM.K
A = MM.A
OK, E_BAD_CRC, E_STATE, E_RANGE = 0, 1, 8, 13
C_ESP_STATE, C_ESP_KEY_RELEASE, C_ESP_NET_SET = 0x0530, 0x053A, 0x0531
REF = os.environ.get('L4R1_REF') or os.path.join(M.ROOT, 'mcpscope', 'ref', 'l4', 'int')
FW = A.make_fw(8192, load=0x43800000, entry=0x40)
D1 = A.make_design(0x0000C401, 4096)


# ====================================================================== S-1: MEM_READ over USB — image, ARM emulation
# Exchange buffers (bytes of requests and replies of both channels, of ESP module frames, of files that passed through them) — per the loader spec.
DENY = {'lin', 'last', 'wl_lin', 'wl_last', 'wl_reply', 'wl_buf', 'in_buf', 'rx', 'ae_frame_buf', 'ae_reply', 'es_reply',
        'es_dsu', 'es_cfg_old', 'fbuf', 'ffil', 'ffil2', 'fdir', 'finf', 'rpath', 'inf_buf', 'dq_inf_buf', 'dq_out'}
DENY_310 = {'rq'}   # 3.1.0: the record of the "reset the module" question holds DSC1 (home network name); absent from older images
# Not exchange buffers: state machine state, counters, screen texts, the menu (from APP.INF and icons — APP_LIST/FILE_READ return
# the same), CRC tables. Returned, as in r7j (MEM_READ is a diagnostic).
ALLOW = {'m_scans', 'm_sel_t', 'm_top', 'm_n', 'm_item', 'lb_key_noted', 'lb_off_failed', 'lb_off_fail_t', 'msg_bad', 'msg',
         'lb_charging', 'lb_t_start', 'lb_t_zero', 'lb_zero', 'lb_t_done', 'lb_seq', 'lb_mv', 'lb_t_smp', 'lb_t_avg', 'lb_cnt',
         'lb_sum', 'kind_last', 'kind_valid', 'kind_t', 'pc_last_ms', 'pc_seen', 'fw_check', 'wl', 'es_bus_stuck', 'eq', 'es',
         'el_ccr', 'el_seq', 'apps_dirty_t', 'apps_dirty', 'al_std_request', 'al_pend', 'ap_why_buf', 'al_kind_used',
         'al_loaded', 'al_rep', 'al_lock_t', 'al_lock_pending', 'al_code', 'al_msg', 'apps_scans', 'n_apps', 'app_order',
         'app_icon', 'apps', 'kh', 'dq', 'eqa', 'upd_self', 'upd', 'ask_last_down', 'ldr_other_busy', 'ldr_mode',
         'ldr_cur_ch', 'reboot_pending', 'usb_forced_on', 'usb_lost_since', 'usb_zero_since', 'usb_next_try',
         'usb_window_end', 'usb_flag', 'usb_poll_at', 'usb_last_type', 'usb_since', 'usb_state', 'usb_reinits',
         'out_stall_drops', 'out_t', 'out_busy_drops', 'out_waits', 'out_frames', 'out_zlp', 'out_off', 'out_len',
         'out_frame', 'rx_handler', 'rx_packets', 'ep1_fixes', 'ep1_reads', 'ep1_tx_csr', 'ep1_tx_fifoadd', 'ep1_rx_fifoadd',
         'ep1_tx_fifosz', 'ep1_rx_fifosz', 'pe_d_out', 'wl_fed_since_tick', 'wl_idle_ticks', 'wl_lin_n', 'wl_pstats',
         'wl_crc32_table', 'fed_since_tick', 'idle_ticks', 'lin_n', 'pstats', 'crc32_table',
         'lf_t', 'lf_valid', 'lf_flag', 'lf_reads', 'lf_skips', 'lf_ok_t', 'al_esp_starting',   # L4.1 (2.4.0): charge flag, waiting for the ESP module
         'm_touch',                                                   # 2.5.0: menu touch state (press y, first item, drag flag)
         'md_font', 'md_font_s_ok', 'md_font_l_ok', 'md_font_saved',  # 2.6.0: menu font in use, font structure checks, stock font pointer
         # 3.0.0: looked at one by one, no bytes of the exchange among them.
         'app_icon96', 'app_about',                                   # icons and the open description: files of the app folder (FILE_READ gives them)
         'm_page', 'm_list', 'm_info_dir', 'm_about', 'm_about_len', 'm_about_first', 'm_st', 'mt',   # menu: page, panel, start shown, finger
         'ui', 'ui_list', 'ui_sig', 'design.4', 'ver.5',              # what the screen shows; two texts of it kept inside menu functions
         'design.5', 'ver.6',                                         # 3.1.0: the same two texts (the compiler numbers them anew)
         'rqa',                                                       # 3.1.0: the reset question on the screen (phase, touch, times)
         'lt', 'lt_tile', 'qs', 'ask_key', 'key_lowbatt',             # screen sentences and question texts, key under the finger, low battery mark
         'ui_ready', 'ui_shown', 'ui_ctx', 'ui_ops', 'ui_strip', 'about_line', 'about_n'}   # drawing: state, draw list, strip, line breaks
FW_USB_RX_BUF, PROTO_TX_ADDR, MAX_RESP = 0x42e6845c, 0x43400000, 2 << 20


def nm_sizes():
    p = os.path.join(REF, 'loader.nmS')
    if not os.path.exists(p) or not os.path.exists(os.path.join(REF, 'loader.bin')):
        pytest.skip('no loader.nmS / loader.bin in ' + REF)
    syms, bss = {}, {}
    for line in open(p):
        f = line.split()
        if len(f) == 4:
            a, n, t, name = int(f[0], 16), int(f[1], 16), f[2], f[3]
            syms[name] = (a, n, t)
            if t in 'bB':
                bss[name] = (a, n)
        elif len(f) == 3:
            syms[f[2]] = (int(f[0], 16), 0, f[1])
    return syms, bss


class Arm:
    """A loader image function in the ARM emulator (unicorn): memory 0x43100000…0x431FFFFF holds loader.bin and a zeroed .bss."""

    STOP = 0x431ffff0

    def __init__(self):
        uc = pytest.importorskip('unicorn')
        from unicorn import arm_const as R
        self.R = R
        self.u = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
        self.u.mem_map(0x43100000, 0x100000)
        self.u.mem_write(0x43100000, open(os.path.join(REF, 'loader.bin'), 'rb').read())
        self.u.mem_map(0x48000000, 0x10000)

    def call(self, addr, *args):
        R = self.R
        for r, v in zip((R.UC_ARM_REG_R0, R.UC_ARM_REG_R1, R.UC_ARM_REG_R2, R.UC_ARM_REG_R3), args):
            self.u.reg_write(r, v & 0xffffffff)
        self.u.reg_write(R.UC_ARM_REG_SP, 0x4800fff0)
        self.u.reg_write(R.UC_ARM_REG_LR, self.STOP)
        self.u.emu_start(addr, self.STOP, count=200000)
        return self.u.reg_read(R.UC_ARM_REG_R0)


def test_bss_symbols_all_classified():
    """Every .bss symbol of the image is a named exchange buffer or a named "not an exchange buffer". A static variable inside a function
    (a name with a dot) cannot get into the MEM_READ list by name: only one that is named in ALLOW may exist (3.0.0: two screen texts)."""
    _, bss = nm_sizes()
    names = set(bss) - {'__bss_start', '__bss_end'}
    assert not [n for n in names - ALLOW if '.' in n], sorted(n for n in names - ALLOW if '.' in n)
    new = 'rqa' in names                                            # an image of 3.1.0 or newer
    assert names - DENY - DENY_310 - ALLOW == set(), 'unclassified .bss symbol: ' + ', '.join(sorted(names - DENY - DENY_310 - ALLOW))
    assert (DENY | (DENY_310 if new else set())) - names == set(), sorted(DENY - names)


def test_memread_usb_refuses_every_exchange_buffer_image():
    """The IMAGE's ldr_memread_usb_ok: every exchange buffer (first byte, last byte, whole, overlapping a neighbour) gives 0; the
    stock firmware receive buffers and the shared reply buffer give 0; every "not an exchange buffer" whole and the loaded part of
    the image give 1."""
    syms, bss = nm_sizes()
    f = syms['ldr_memread_usb_ok'][0]
    arm = Arm()
    for name in sorted(DENY | (DENY_310 & set(bss))):
        a, n = bss[name]
        for addr, ln in ((a, 1), (a + n - 1, 1), (a, n), (a - 4, 8), (a + n - 4, 8)):
            assert arm.call(f, addr, ln) == 0, (name, hex(addr), ln)
    for addr, ln in ((FW_USB_RX_BUF, 1), (FW_USB_RX_BUF + 511, 1), (PROTO_TX_ADDR, 16), (PROTO_TX_ADDR + 16 + MAX_RESP, 4)):
        assert arm.call(f, addr, ln) == 0, hex(addr)
    for name in sorted(ALLOW & set(bss)):                     # L4.1: the list is shared by 2.3.2 and 2.4.0 — only the symbols of this image
        a, n = bss[name]
        if n:
            assert arm.call(f, a, n) == 1, name
    lo, hi = syms['__load_start'][0], syms['__load_end'][0]
    assert arm.call(f, lo, hi - lo) == 1
    assert arm.call(f, FW_USB_RX_BUF + 512, 16) == 1


def test_memread_wl_last_was_the_finding():
    """Finding S-1 literally: MEM_READ(wl_last, 272) over USB is refused (Wi-Fi channel reply cache), and so is last of the USB channel."""
    syms, bss = nm_sizes()
    arm = Arm()
    f = syms['ldr_memread_usb_ok'][0]
    assert arm.call(f, bss['wl_last'][0], 272) == 0 and arm.call(f, bss['last'][0], 272) == 0


# ====================================================================== menu tick model
def install(d, folder='MCP', designs=True):
    base = '/apps/' + folder
    d.mkdir(base)
    d.put(base + '/APP.BIN', FW)
    t = 'format=1\nname=MCP SCOPE\ntext=Oscilloscope for MCP\nversion=1.0\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW)
    if designs:
        d.mkdir(base + '/FPGA')
        d.put(base + '/FPGA/0000C401.FPG', D1)
        t += 'design.FAST=FPGA/0000C401.FPG\ndesign_default=FAST\n' + A.sumline('FPGA/0000C401.FPG', D1)
    d.put(base + '/APP.INF', t.encode())


class Box:
    def __init__(self, d):
        self.d = d
        self.pc = W.Pc(d)

    def run(self, ms, down=0, xy=(0, 0)):
        return self.pc.tick(max(1, ms // 16), down, xy)


def make(key=0, connect=True, v0150=True):
    d = MM.MenuDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.set_now(1000)
    d.mod_reset()
    if v0150:
        d.mod_cfg(K.M_V0150, 1)
    d.mod_cfg(K.M_KEY, key)
    d.mod_cfg(K.M_PIN6, 1)                         # the FPGA design holds power: "release key" does not turn the device off (model)
    d.restart()                                    # loader started (power-on, REBOOT, watchdog)
    d.set_batt(7)
    d.counts_reset()
    install(d)
    install(d, 'NODES', designs=False)
    if connect:
        d.tcp_connect()
    return Box(d)


@pytest.fixture
def box():
    b = make()
    yield b
    assert b.d.ep(0) == 0, 'S-7: ESP module window open at point %d' % b.d.ep(1)
    assert b.d.m(MM.MH_TX_OPEN) == 0 and b.d.m(MM.MH_LOCK_S_OPEN) == 0 and b.d.m(MM.MH_POLLS_WAITING) == 0


@pytest.fixture
def held():
    b = make(key=1)
    yield b
    assert b.d.ep(0) == 0, 'S-7: ESP module window open at point %d' % b.d.ep(1)
    assert b.d.m(MM.MH_TX_OPEN) == 0 and b.d.m(MM.MH_LOCK_S_OPEN) == 0 and b.d.m(MM.MH_POLLS_WAITING) == 0

HELD = 'The power button does not work: the module keeps the power on.'
UNVERIFIED = 'The module no longer keeps the power on. This is not checked yet.'


def start(d, folder, kind=''):
    return d.acmd(A.C_APP_START, folder.encode() + b'\0' + (kind.encode() + b'\0' if kind else b''))


# ---------------------------------------------------------------------- S-2: menu entry, key held
def test_menu_entry_reads_dsf1_key_held_source_unknown(held):
    """The key stayed held (the loader restarted: the RAM record is gone): the first poll is frame 8 "state"; a record with source
    "unknown", no question, a line with a POWER OFF button; the PC sees GET_STATUS 13 (text), APP_LIST 6, ESP_STATE."""
    b, d = held, held.d
    k8 = d.mod(K.S_OP10 + 0), d.mod(MM.K.S_KEY)
    b.run(32)
    s = d.key()
    assert (s['on'], s['origin'], s['q']) == (1, MM.KO_UNKNOWN, K.KQ_NONE)
    assert d.m(MM.MH_DSF_DUE) == 0
    assert d.key_line() == HELD and d.L.mh_key_off_button() == 1
    assert d.L.mh_key_status_text().startswith(b'loader: KEY HELD by the ESP module (source unknown)')
    assert d.L.mh_get_status_detail() == A.AL_KEY_HELD and d.list_status() == 6
    assert d.ui(d.now())['q'] == 0                        # no question on screen (nothing to retry)
    st, out, _, _ = d.acmd(C_ESP_STATE)
    assert st == OK and struct.unpack_from('<10I', out, 252)[9] == 1
    b.run(130000)                                          # the loader decides nothing by itself
    assert d.mod(K.S_OP10 + 6) == 0 and d.mod(K.S_KEY) == 1 and d.key()['on'] == 1
    assert k8[1] == 1


def test_menu_entry_key_released_no_record(box):
    b, d = box, box.d
    b.run(32)
    assert d.m(MM.MH_DSF_DUE) == 0 and d.key()['on'] == 0 and d.key_line() == '' and d.list_status() == 0


def test_unknown_standard_and_no_design_refused(held):
    """A "Standard" request from the PC and an app without an FPGA design are refused with "key held" (13); an app with a design retries the load (decision)."""
    b, d = held, held.d
    b.run(32)
    st, _, text, det = start(d, '')
    assert (st, det) == (E_STATE, A.AL_KEY_HELD), (st, text, det)
    assert d.L.l3a_std_request() == 0
    st, _, text, det = start(d, 'NODES')
    assert (st, det) == (E_STATE, A.AL_KEY_HELD), (st, text, det)
    assert d.key()['on'] == 1 and d.jumped() is None


def test_unknown_released_by_pc_esp_key_release(held):
    b, d = held, held.d
    b.run(32)
    st, out, text, _ = d.acmd(C_ESP_KEY_RELEASE)
    assert st == OK, text
    fl = struct.unpack_from('<I', out)[0]
    assert fl & 1 and fl & 2 and not fl & 4 and not fl & 16
    assert d.mod(K.S_KEY) == 0 and d.key()['on'] == 0 and d.key_line() == '' and d.L.mh_key_off_button() == 0


def test_unknown_power_off_by_tap_on_the_line(held):
    """Tapping the line's POWER OFF button: on the next tick, frame 10 op 6 ("releasing" screen), the record is cleared."""
    b, d = held, held.d
    b.run(32)
    assert d.L.mh_key_off_tap() == 1
    assert d.key()['q'] == K.KQ_OFF and d.L.mh_key_off_button() == 0
    b.run(64)
    assert d.mod(K.S_OP10 + 6) == 1 and d.mod(K.S_KEY) == 0 and d.key()['on'] == 0 and d.key()['q'] == K.KQ_NONE


def test_unknown_power_off_fails_old_module_line_stays():
    """ESP module older than 0.15.0: does not know op 6 — the record stays, no question (source unknown), line "POWER OFF failed"."""
    b = make(key=1, v0150=False)
    d = b.d
    b.run(32)
    assert d.L.mh_key_off_tap() == 1
    b.run(64)
    s = d.key()
    assert (s['on'], s['q'], s['off_res']) == (1, K.KQ_NONE, K.KR_UNSUPPORTED)
    assert d.key_line() == 'Power off failed. ' + HELD and d.L.mh_key_off_button() == 1
    assert d.ep(0) == 0


def test_entry_module_silent_then_answers():
    """The ESP module is silent at entry: no record, DSF1 is pending (dsf_due); once it talks, the next poll (after the window closes) reads it."""
    b = make(key=1)
    d = b.d
    d.mod_cfg(EM.M_SILENT, 1)
    d.L.tcp_close()
    b.run(500)
    assert d.m(MM.MH_DSF_DUE) == 1 and d.key()['on'] == 0
    d.mod_cfg(EM.M_SILENT, 0)
    b.run(4000)
    assert d.m(MM.MH_DSF_DUE) == 0 and d.key()['on'] == 1 and d.key()['origin'] == MM.KO_UNKNOWN
    assert d.ep(0) == 0 and d.m(MM.MH_TX_OPEN) == 0


def test_m4_record_dropped_when_module_says_released(held):
    """M-4: the key was released bypassing the loader (ESP module HTTP, ESP module restart) — the next DSF1 (every second poll while
    the record stands) clears the record; "Standard" is allowed again."""
    b, d = held, held.d
    b.run(32)
    assert d.key()['on'] == 1
    d.mod_cfg(K.M_KEY, 0)
    b.run(2600)
    assert d.key()['on'] == 0 and d.key_line() == ''
    assert start(d, '')[0] == OK


def test_m4_pc_origin_record_dropped_too(box):
    """M-4 also for a "started by the PC" record: the ESP module said "released" — the record is cleared."""
    b, d = box, box.d
    b.run(32)
    d.L.l4b_key_set(1, b'MCP', b'', b'test', 1)
    d.mod_cfg(K.M_KEY, 1)
    b.run(2600)
    assert d.key()['on'] == 1 and d.key()['origin'] == K.KO_PC
    d.mod_cfg(K.M_KEY, 0)
    b.run(2600)
    assert d.key()['on'] == 0


# ---------------------------------------------------------------------- M-3
def _deaf_dsf_after_op6(d):
    """The ESP module is deaf exactly for the DSF1 read after op 6 (transfers No. n+3 … n+11: 3 class A attempts of 3 transfers each —
    frame, idle, read); "release" (n … n+2) goes through, and so does the state wait by frame 10 after the failure."""
    n = d.mod(K.S_TX)
    d.L.mod_deaf_range(n + 3, n + 12)


def test_m3_key_release_dsf_unread_marked(held):
    b, d = held, held.d
    b.run(32)
    _deaf_dsf_after_op6(d)
    st, out, text, _ = d.acmd(C_ESP_KEY_RELEASE)
    assert st == OK, text
    fl = struct.unpack_from('<I', out)[0]
    assert fl & 1 and not fl & 2 and fl & 16, hex(fl)
    assert d.mod(K.S_KEY_CMD_REL) == 1
    assert d.key()['on'] == 0 and d.L.mh_key_unv() == 1
    b.run(16)
    assert d.key_line() == '' and d.ui(d.now())['msg'] == UNVERIFIED
    b.run(4000)
    st, out, _, _ = d.acmd(C_ESP_STATE)                    # the next DSF1 read decides
    assert st == OK and d.L.mh_key_unv() == 0 and d.key_line() == ''
    b.run(16)
    assert 'msg' not in d.ui(d.now())


def test_m3_power_off_tap_dsf_unread_marked(held):
    b, d = held, held.d
    d.L.tcp_close()
    b.run(32)
    x = d.w(W.WS_XCHG)
    while d.w(W.WS_XCHG) == x:                             # tick right after a Wi-Fi exchange: the next one is 250 ms later
        b.run(16)
    d.L.mh_key_off_tap()
    _deaf_dsf_after_op6(d)
    b.run(16)
    assert d.mod(K.S_KEY_CMD_REL) == 1 and d.key()['on'] == 0 and d.L.mh_key_unv() == 1
    assert d.key_line() == '' and d.ui(d.now())['msg'] == UNVERIFIED
    b.run(4000)


# ---------------------------------------------------------------------- M-1
def test_m1_empty_battery_with_key_held_does_nothing():
    """lb_decide (loader.c lb_shutdown_if_empty): empty for >= 60 s, 30 samples, after 2 min, no charging and no link — power off;
    key held (any source) — LBD_KEY: nothing is written to the FPGA, "power off FAILED" is not shown (No. 123)."""
    L = MM.lib()
    now = 500000
    base = dict(now=now, zero_n=40, t_zero=now - 70000, t_start=1, charging=0, usb=0, pc_seen=0, pc_last=0, q_busy=0,
                key_held=0, off_failed=0, off_fail_t=0)

    def dec(**kw):
        a = dict(base, **kw)
        return L.mh_lb_decide(*(a[k] for k in ('now', 'zero_n', 't_zero', 't_start', 'charging', 'usb', 'pc_seen', 'pc_last',
                                                'q_busy', 'key_held', 'off_failed', 'off_fail_t')))
    assert dec() == MM.LBD_OFF
    assert dec(key_held=1) == MM.LBD_KEY
    assert dec(key_held=1, off_failed=1, off_fail_t=now - 1000) == MM.LBD_KEY
    assert dec(off_failed=1, off_fail_t=now - 1000) == MM.LBD_WAIT and dec(off_failed=1, off_fail_t=now - 61000) == MM.LBD_OFF
    for kw in (dict(usb=1), dict(pc_seen=1, pc_last=now - 1000), dict(q_busy=1), dict(charging=1), dict(zero_n=29),
               dict(t_zero=now - 59000), dict(t_start=now - 100000)):
        assert dec(**kw) == MM.LBD_WAIT and dec(key_held=1, **kw) == MM.LBD_WAIT, kw


def test_m1_loader_source_uses_decision_and_text():
    src = open(os.path.join(HERE, '..', 'src', 'loader.c'), encoding='utf-8').read()
    body = src[src.index('static void lb_shutdown_if_empty(void)'):src.index('/* ---- own-loop menu')]
    assert 'lb_decide(' in body and '(u32)ldr_key_held()' in body and 'if (d != LBD_OFF)' in body
    assert body.index('if (d != LBD_OFF)') < body.index('ldr_power_off();')
    assert 'ldr_lowbatt_key(d == LBD_KEY);' in body                          # 3.0.0: the words are in ldr_text.c
    draw = body[body.index('if (d != LBD_OFF)'):]
    assert draw.index('gfx_present();') < draw.index('< 3000 && i <') < draw.index('ldr_power_off();') < draw.index('ldr_note(LN_LOWBATT_FAILED);')


# ---------------------------------------------------------------------- S-3: run_menu gates
def fill_wifi_stalled(b):
    """The PC reply over Wi-Fi is sent and not accepted (the client does not read, the ESP module ring is full)."""
    d = b.d
    data = bytes(60000)
    for pl in M.fsmodel.file_write_payloads('/apps/MCP/Z.DAT', data, 4096):
        assert b.pc.usb(M.C_FILE_WRITE, pl)[0] == M.OK
    d.L.tcp_hold(1)
    for _ in range(6):
        b.pc.send('wifi', M.C_FILE_READ, struct.pack('<II', 0, 60000) + b'/apps/MCP/Z.DAT\0')
        b.run(200)
    assert d.w(W.WS_OUT)


def test_c3_retry_waits_for_wifi_reply(box):
    """The "retry" action waits until the PC reply over Wi-Fi is accepted by the ESP module; while it waits the channel takes no new requests and there are no polls."""
    b, d = box, box.d
    b.run(32)
    fill_wifi_stalled(b)
    d.design(A.AK_STOCK, 0, 0, -1)                     # lifting the lock fails — the lock is polled once per 1 s
    d.L.mh_lock_pending(1)
    s0, k0 = d.m(MM.MH_LOCK_S), d.mod(K.S_OP10 + 0)
    d.L.mh_retry_arm(b'MCP')
    b.run(3000)
    assert d.m(MM.MH_RETRY) == 0 and d.w(W.WS_OUT)
    assert d.m(MM.MH_LOCK_S) == s0 and d.mod(K.S_OP10 + 0) == k0      # neither an L2 poll nor a 0x6C lock poll
    d.L.tcp_hold(0)
    for _ in range(400):
        b.run(16)
        if d.m(MM.MH_RETRY):
            break
    assert d.m(MM.MH_RETRY) == 1 and not d.w(W.WS_OUT)
    assert d.w(W.WS_STALLS) == 0 and d.w(W.WS_DROPS) == 0               # the reply arrived, not dropped
    b.run(3000)
    assert d.m(MM.MH_LOCK_S) > s0                                       # the wait is over — polls again


def test_c3_retry_wait_bounded_5s_plus_window(box):
    """The client does not read, the ESP module went silent: "retry" runs no later than 5 s (reply dropped) + 3025 ms (window) after
    the selection; while the window is open, not a single frame (checked by the model tick)."""
    b, d = box, box.d
    b.run(32)
    fill_wifi_stalled(b)
    t0 = d.now()
    d.L.mh_retry_arm(b'MCP')
    d.mod_cfg(EM.M_SILENT, 1)
    for _ in range(1000):
        b.run(16)
        if d.m(MM.MH_RETRY):
            break
    dt = d.m(MM.MH_T_RETRY) - t0
    assert d.m(MM.MH_RETRY) == 1 and d.w(W.WS_STALLS) >= 1
    assert 5000 <= dt <= 5000 + 3025 + 48, dt
    d.mod_cfg(EM.M_SILENT, 0)


def test_c3_standard_waits_for_wifi_reply_then_bounded(box):
    """A "Standard" request from the PC goes through the same gates (function menu_nor_action): it waits for the Wi-Fi reply."""
    b, d = box, box.d
    b.run(32)
    fill_wifi_stalled(b)
    t0 = d.now()
    d.L.mh_std_request()
    b.run(2000)
    assert d.m(MM.MH_STD) == 0
    for _ in range(600):
        b.run(16)
        if d.m(MM.MH_STD):
            break
    assert d.m(MM.MH_STD) == 1 and d.m(MM.MH_T_STD) - t0 <= 5000 + 3025 + 48


def test_c3_lock_poll_waits_for_closed_window(box):
    """apps_lock_poll (0x6C lock): while the ESP module window is open there is no frame 8; the window closed (3025 ms) — poll."""
    b, d = box, box.d
    b.run(32)
    d.L.tcp_close()
    d.design(A.AK_STOCK, 0, 0, -1)                     # lifting the lock fails — the lock is polled once per 1 s
    d.L.mh_lock_pending(1)
    b.run(1100)
    s1 = d.m(MM.MH_LOCK_S)
    assert s1 >= 1
    d.L.mh_window_open()
    t0 = d.now()
    b.run(2900)
    assert d.m(MM.MH_LOCK_S) == s1 and d.now() - t0 < 3025
    b.run(1300)
    assert d.m(MM.MH_LOCK_S) > s1


def test_c3_waiting_item_holds_polls(box):
    """The start of a touched item waits — no polls; it no longer waits — polls again. (Until 2.6.0 the selection before a second touch
    held them too; 3.0.0 has no selection: tests/test_menu_ui.py test_panel_does_not_hold_polls_or_wifi, test_only_m_go_holds_the_module.)"""
    b, d = box, box.d
    b.run(32)
    d.L.tcp_close()
    d.design(A.AK_STOCK, 0, 0, -1)                     # lifting the lock fails — the lock is polled once per 1 s
    d.L.mh_lock_pending(1)
    d.L.mh_set_go(1)
    d.L.mu_window(1)                                   # the reply window is open: the start waits
    s0, k0 = d.m(MM.MH_LOCK_S), d.mod(K.S_OP10 + 0)
    b.run(2900)
    assert d.m(MM.MH_GO) == 0 and d.m(MM.MH_LOCK_S) == s0 and d.mod(K.S_OP10 + 0) == k0
    b.run(3000)
    assert d.m(MM.MH_GO) == 1 and d.m(MM.MH_LOCK_S) > s0 and d.mod(K.S_OP10 + 0) > k0


def test_c3_run_menu_calls_the_gate_functions():
    """loader.c run_menu calls exactly these functions (otherwise the tests above would check the wrong code)."""
    src = open(os.path.join(HERE, '..', 'src', 'loader.c'), encoding='utf-8').read()
    body = src[src.index('static void run_menu(void)'):src.index('/* ---- protocol ---- */')]
    for s in ('ldr_esp_menu_enter();', 'ldr_wifi_service(now, menu_nor_waiting(m_go));', 'if (menu_files_ready(now))',
              'switch (menu_step(now)) {'):
        assert s in body, s
    menu = open(os.path.join(HERE, '..', 'src', 'ldr_mdraw.c'), encoding='utf-8').read()   # 3.0.0: the actions and polls moved here
    step = menu[menu.index('static int menu_step(u32 now)'):]
    order = [step.index(s) for s in ('switch (menu_nor_action(now, m_go)) {', 'case MA_STD:', 'case MA_PEND:', 'case MA_RETRY:', 'case MA_GO:',
                                     'if (menu_polls(now, m_go))', 'apps_menu_need(m_scans, now, ldr_q_busy())')]
    assert order == sorted(order)
    assert menu.count('apps_launch(') == 2 and menu.count('apps_run_pending(') == 1   # a start only in menu_step (MA_GO through menu_start, MA_RETRY) and MA_PEND
    for s in ('ldr_esp_poll(', 'apps_lock_poll(', 'ldr_esp_nor_free(', 'wl_tx_busy('):
        assert s not in body and s not in menu, s          # the conditions live only in ldr_menu.c
    assert '#include "ldr_menu.c"' in src and 'static int menu_usb_busy(void) { return out_frame != 0; }' in src
    dev = open(os.path.join(HERE, '..', 'src', 'ldr_apps_dev.c'), encoding='utf-8').read()
    fr = dev[dev.index('static int ae_frame('):dev.index('static void ae_take(')]
    assert fr.count('es_sent();') == 2 and fr.count('es_reply_good();') == 1      # frame 8 for the lock and for the load — window accounting


# ---------------------------------------------------------------------- M-5
def test_m5_wifi_reject_wipes_wifi_not_usb(box):
    """ESP_NET_SET over Wi-Fi with a bad data CRC — the Wi-Fi parser rejects it (E_BAD_CRC); the Wi-Fi copies are wiped (the taken
    bytes of the ESP module reply, the parse buffer); the USB buffer wipe (es_env_wipe_secret) is not called."""
    b, d = box, box.d
    b.run(32)
    pl = struct.pack('<III', 1, 4, 8) + b'home'.ljust(32, b'\0') + b'SECRETPW'.ljust(64, b'\0')
    fr = bytearray(W.frame(C_ESP_NET_SET, 77, pl))
    fr[-1] ^= 0xff
    w0, e0 = d.w(W.WS_WIPES), d.ep(2)
    b.pc.send('wifi', C_ESP_NET_SET, raw=bytes(fr), seq=77)
    f = b.pc.wait('wifi', 77, 200)
    assert f is not None and f[2] == E_BAD_CRC
    assert d.w(W.WS_WIPES) == w0 + 1 and d.ep(2) == e0
    assert not d.L.wh_wlin_has(b'SECRETPW', 8) and d.w(W.WS_REPLY_NZ) == 0
    assert d.mod(EM.S_K11) == 0
