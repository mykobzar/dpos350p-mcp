"""L2-V: PC library for the ESP_* and APP_DELETE commands over the loader link (`tools/l1/link.py`, `DposLink`; the link is not copied).
Rules (loader spec):
  - a command is sent only if the loader declared bit 19 (ESP_*) or 20 (APP_DELETE) in GET_INFO;
  - reading commands (ESP_STATE, ESP_FW_STAT, APP_DELETE_STAT) are repeated after reconnecting when the link drops;
  - acting ones (ESP_NET_SET, ESP_NET_FORGET, ESP_FW_DATA, ESP_FW_APPLY, ESP_FW_CONFIRM, ESP_RESTART, APP_DELETE) are NOT repeated blindly
    when the link drops: `Unsure` — "sent, outcome not verified" (detail 24); the PC reads the state and decides itself;
  - ESP_FW_BEGIN (repeating the same fields does not reset reception) and ESP_FW_CANCEL (repeatable) are repeated;
  - the password lives only in a bytearray while being sent and is wiped; it never gets into the journal, messages or repr.
`AllowLink` — the "second line" on the PC side: only commands from the task list pass through it.
Reply timeout (L2-S: "wait for an ESP_* reply at least 7 s"): all `Esp` requests wait `ESP_TIMEOUT_S`.
The loader holds an ESP_* command inside one call until the ESP module reply window closes (loader spec: 3000 ms after the last
transfer plus 25 ms): with a silent ESP module ≈ 6.2 s (state wait ≤ 3 s + 3.025 s); with an ESP module replying at the very end
of each wait — up to ≈ 9.2 s (two 3 s waits and the window close). Before the command the loader may be busy with the same in a menu
tick (after an answer to a question: "apply" or "cancel" to the ESP module, up to ≈ 9.2 s) — the PC request waits in the USB buffer. Sum ≈ 18.4 s;
`ESP_TIMEOUT_S` = 20 s."""
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1.installer import Refused
from mcpscope.tools.l2 import esp_proto as P


ESP_TIMEOUT_S = 20.0


class Unsure(L.LinkLost):
    """Command sent, the link dropped: outcome unknown."""


class AllowLink(L.Link):
    """Passes only the listed commands; anything else is refused BEFORE sending."""

    def __init__(self, link, allowed):
        self.link, self.allowed = link, frozenset(allowed)

    def request(self, cmd, payload=b'', timeout=None):
        if cmd not in self.allowed:
            raise Refused('command %#06x is not allowed for this tool' % cmd)
        return self.link.request(cmd, payload, timeout)

    def reconnect(self, wait_s=30.0):
        return self.link.reconnect(wait_s)

    def close(self):
        return self.link.close()

    def __getattr__(self, k):
        return getattr(self.link, k)


FW_READ = (L.GET_INFO, L.BATTERY, P.ESP_STATE, P.ESP_FW_STAT)
INSTALL_CMDS = FW_READ + (P.ESP_FW_BEGIN, P.ESP_FW_DATA, P.ESP_FW_APPLY, P.ESP_FW_CONFIRM, P.ESP_FW_CANCEL)
PROBE_CMDS = FW_READ + (P.ESP_FW_BEGIN, P.ESP_FW_DATA, P.ESP_FW_CANCEL)     # L2-G: without APPLY and CONFIRM
CTL_CMDS = FW_READ + (P.ESP_NET_SET, P.ESP_NET_FORGET, P.ESP_RESTART, P.ESP_FW_CANCEL)
RESET_CMDS = FW_READ + (P.ESP_FACTORY_RESET, P.ESP_FACTORY_RESET_STAT)   # T8: nothing else passes for `factory-reset`


class Esp:
    def __init__(self, link, info=None):
        self.link, self.info = link, info

    # ---- capabilities
    def need_cap(self, bit):
        if self.info is None:
            self.info = L.get_info(self.link)
        if not self.info.caps & bit:
            raise P.NoCapability(bit.bit_length() - 1)

    def _read(self, cmd, payload=b''):
        return L.retry(self.link, cmd, payload, timeout=ESP_TIMEOUT_S)

    def _act(self, cmd, payload=b''):
        """One send; a link drop — Unsure (do not repeat blindly)."""
        try:
            return self.link.request(cmd, payload, ESP_TIMEOUT_S)
        except L.LinkLost as e:
            raise Unsure('%#06x sent, the link dropped (%s): outcome not verified' % (cmd, e)) from None

    # ---- state and network
    def state(self):
        self.need_cap(P.CAP_ESP)
        return P.parse_esp_state(self._read(P.ESP_STATE))

    def fw_stat(self):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._read(P.ESP_FW_STAT))

    def net_set(self, ssid, password, ap=False):
        """Home network (ssid, password) or own access point password (ap=True, ssid ignored). → DSC1 after the frame."""
        self.need_cap(P.CAP_ESP)
        buf = P.pack_net_set(2, b'', password) if ap else P.pack_net_set(1, ssid, password)
        try:
            return P.parse_dsc1(self._act(P.ESP_NET_SET, buf))
        finally:
            P.wipe(buf)

    def net_forget(self):
        self.need_cap(P.CAP_ESP)
        return P.parse_dsc1(self._act(P.ESP_NET_FORGET))

    def admin_pass(self, password):
        """ESP_NET_SET op 4: the admin password of the module (loader 3.1.0, module 0.16.0). → DSC1 after the frame. On an older
        module — DeviceError (E_UNSUPPORTED, detail 28); settings lock of the module taken — E_BUSY, detail 0x0102 (repeat)."""
        self.need_cap(P.CAP_ESP)
        self.need_cap(P.CAP_ESP_SETUP)
        buf = P.pack_net_set(4, b'', password)
        try:
            return P.parse_dsc1(self._act(P.ESP_NET_SET, buf))
        finally:
            P.wipe(buf)

    def factory_reset(self):
        """ESP_FACTORY_RESET: only the request — the loader puts the question on the screen. → RST block."""
        self.need_cap(P.CAP_ESP)
        self.need_cap(P.CAP_ESP_SETUP)
        return P.parse_rst_block(self._act(P.ESP_FACTORY_RESET))

    def factory_reset_stat(self):
        self.need_cap(P.CAP_ESP)
        self.need_cap(P.CAP_ESP_SETUP)
        return P.parse_rst_block(self._read(P.ESP_FACTORY_RESET_STAT))

    def restart(self):
        """→ None on success. On 0.14.2 — DeviceError (E_UNSUPPORTED, detail 21)."""
        self.need_cap(P.CAP_ESP)
        self._act(P.ESP_RESTART)

    # ---- ESP module firmware
    def fw_begin(self, length, crc, probe=False, version=''):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._read(P.ESP_FW_BEGIN, P.pack_fw_begin(length, crc, P.FL_PROBE if probe else 0, version)))

    def fw_data(self, total, offset, crc_total, data):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._act(P.ESP_FW_DATA, P.pack_fw_data(total, offset, crc_total, data)))

    def fw_apply(self, length, crc):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._act(P.ESP_FW_APPLY, P.pack_fw_apply(length, crc)))

    def fw_confirm(self):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._act(P.ESP_FW_CONFIRM))

    def fw_cancel(self):
        self.need_cap(P.CAP_ESP)
        return P.parse_fw_block(self._read(P.ESP_FW_CANCEL))

    def max_data(self):
        """Data of one ESP_FW_DATA: min(4064, MAX_REQ − 12) (loader spec)."""
        if self.info is None:
            self.info = L.get_info(self.link)
        return max(1, min(P.DATA_MAX, self.info.max_req - 12))

    def send_image(self, data, crc, version='', probe=False, log=None, max_stuck=3):
        """Transfer the image: BEGIN → DATA × n by `rx_next` → the FW block in which the ESP module is READY (or PROBE_OK). A lost reply
        to a chunk — read ESP_FW_STAT and continue from `rx_next`. A device refusal — DeviceError as is."""
        total = len(data)
        blk = self.fw_begin(total, crc, probe, version)
        want = P.M_PROBE_OK if probe else P.M_READY
        step, stuck = self.max_data(), 0
        while True:
            d = blk['dsu']
            if d is None:
                raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'ESP module state block is invalid', 16)
            if d['state'] == want and d['rx_next'] == total:
                return blk
            if d['state'] not in ((P.M_PROBE_RX,) if probe else (P.M_RX,)) or d['rx_next'] > total:
                raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'ESP module in state %s during reception' % P.M_NAMES[d['state']], 18)
            off = d['rx_next']
            piece = data[off:off + step]
            try:
                nb = self.fw_data(total, off, crc, piece)
            except Unsure:
                self.link.reconnect()
                nb = self.fw_stat()
            nd = nb['dsu']
            if nd is not None and nd['rx_next'] > off:
                stuck = 0
            else:
                stuck += 1
                if stuck > max_stuck:
                    raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'ESP module does not accept chunks: rx_next did not grow %d times' % stuck, 16)
            if log and (nd or d)['rx_next'] // 65536 != off // 65536:
                log('image: received %d of %d' % ((nd or d)['rx_next'], total))
            blk = nb

    # ---- app deletion
    def app_delete(self, path, whole=True):
        self.need_cap(P.CAP_APP_DELETE)
        return P.parse_app_delete_stat(self._act(P.APP_DELETE, P.pack_app_delete(path, whole)))

    def app_delete_stat(self):
        self.need_cap(P.CAP_APP_DELETE)
        return P.parse_app_delete_stat(self._read(P.APP_DELETE_STAT))


def poll_terminal(ctx, read, terminal, limit_s, step_s=1.0, on_state=None, reconnect_s=30.0):
    """Poll the question state every `step_s` by the installer clock until it becomes terminal. A link drop — reconnect and
    continue (we read, change nothing); if that fails — LinkLost. → the last state (dict) or None after the `limit_s` timeout."""
    t_end = ctx.now() + limit_s
    last = None
    while True:
        try:
            s = read()
        except L.LinkLost:
            ctx.link.reconnect(reconnect_s)
            s = None
        if s is not None:
            if on_state and (last is None or s['state'] != last['state'] or s.get('phase') != last.get('phase')):
                on_state(s)
            last = s
            if s['state'] in terminal:
                return s
        if ctx.now() >= t_end:
            return None
        ctx.sleep(step_s)


# ---------------------------------------------------------------- app deletion (loader spec: APP_DELETE)
ASK_DELETE_LIMIT_S = 60 + 45.0         # 60 s for the operator answer (loader spec) + waiting for a free screen and a margin


class DeleteDeclined(Exception):
    """The operator refused or did not answer: nothing deleted."""


class DeleteFailed(Exception):
    """Deletion not performed or not verified; the text says what is known."""


def remove_app(ctx, path, say=None, attempts=2):
    """APP_DELETE of target 1 (the whole folder `/apps/<NAME>`; the PC copy of CAL/ and its comparison are done BEFORE the call) → wait for the outcome via
    APP_DELETE_STAT → check that the folder is gone from the disk. `ctx.link` — a link that passes APP_DELETE; `ctx.info` — GET_INFO (bit 20).
    Link drop on the request: read the state; the acting request is repeated at most `attempts` times and only if the folder is still in place.
    Exceptions: DeleteDeclined (operator refused/was silent — nothing deleted), DeleteFailed (other), P.NoCapability (no bit 20)."""
    say = say or ctx.log
    esp = Esp(ctx.link, ctx.info)
    esp.need_cap(P.CAP_APP_DELETE)
    folder = path.rsplit('/', 1)[1]

    def on_state(s):
        ctx.log('delete question: %s' % P.DEL_NAMES[s['state']] + (' (phase %d)' % s['phase'] if s['state'] == P.DEL_WAITING else ''))
        if s['state'] == P.DEL_WAITING and s['phase'] == 0:
            say('DEVICE: take your finger off the screen — the question will appear on a free screen')
        elif s['state'] == P.DEL_WAITING:
            say('DEVICE, SCREEN: "DELETE APPLICATION" (%s). To delete — hold "DELETE" for 2 seconds (touches are not accepted during the first second); '
                'refuse — "CANCEL". Answer within 60 s, no answer = refusal, nothing is deleted. Do not switch the device off.' % folder)
        elif s['state'] == P.DEL_REMOVING:
            say('DEVICE: deleting, DO NOT SWITCH OFF the device')

    def gone():
        return L.file_list(ctx.link, path) is None

    for attempt in range(attempts):
        st = None
        try:
            st = esp.app_delete(path, True)
            ctx.log('APP_DELETE request accepted: question on the device screen')
        except Unsure as e:
            ctx.log('the link dropped during the APP_DELETE request (%s): reading the state' % type(e).__name__)
            ctx.link.reconnect()
        except L.DeviceError as e:
            raise DeleteFailed('APP_DELETE refused: %s. Nothing deleted' % P.explain(e)) from None
        if st is None:
            s = esp.app_delete_stat()
            if gone():
                return 'deleted (the folder is not on the disk)'
            if not (s['state'] in (P.DEL_WAITING, P.DEL_REMOVING) and s['folder'].lower() == folder.lower()):
                ctx.log('no question (state: %s): the request did not arrive, repeating (%d of %d)' % (P.DEL_NAMES[s['state']], attempt + 1, attempts))
                continue
        else:
            on_state(st)
        s = poll_terminal(ctx, esp.app_delete_stat, P.DEL_TERMINAL, ASK_DELETE_LIMIT_S, on_state=on_state)
        if s is None:
            raise DeleteFailed('operator answer not received within %d s (the loader should have refused itself after 60 s): outcome not verified; do not switch the device off'
                               % ASK_DELETE_LIMIT_S)
        if s['state'] in (P.DEL_DECLINED, P.DEL_TIMEOUT):
            raise DeleteDeclined('operator declined' if s['state'] == P.DEL_DECLINED else 'operator did not answer within 60 s')
        if s['state'] == P.DEL_COND:
            raise DeleteFailed('delete not started: the condition changed after confirmation (reason %d: %s); nothing deleted' % (
                s['reason'], P.DETAIL.get(s['reason'], '?')))
        if s['state'] == P.DEL_FAILED:
            raise DeleteFailed('delete failed: some files may remain (status %d); the CAL/ copy is on the PC' % s['reason'])
        if not gone():
            raise DeleteFailed('the loader reported "deleted", but folder %s is still on the disk' % path)
        return 'deleted and verified: %s' % path
    raise DeleteFailed('APP_DELETE request did not reach the loader in %d attempts; nothing deleted' % attempts)
