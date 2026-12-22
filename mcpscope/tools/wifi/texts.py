"""W1: plain-language texts for loader refusals and states (codes — `loader/src/ldr_apps.h`, `loader.c`, `ldr_wifi.c`, per the loader spec)."""
# AL_* — reason a start was refused (GET_STATUS `detail`, APP_START answer)
AL = {
    1: ('AL_NO_APP', 'no such app folder in /apps'),
    2: ('AL_NOT_WHOLE', 'the app is not fully installed or is damaged (see `apps`)'),
    3: ('AL_FW', 'the app firmware is unusable (length, checksum or header)'),
    4: ('AL_NO_KIND', 'APP.INF has no FPGA design of this kind (or the app has no designs)'),
    5: ('AL_DESIGN_FILE', 'the FPGA design file is missing, has the wrong size or a checksum mismatch'),
    6: ('AL_BATT', 'battery below 50 % — loading an FPGA design needs ≥ 50 %: charge the device (switched off)'),
    7: ('AL_ESP', 'the ESP module did not answer or was busy while loading the FPGA design'),
    8: ('AL_LOCK', 'the power-button lock (register 0x6C) was not confirmed: FPGA design not loaded'),
    9: ('AL_IDENT', 'FPGA design not identified after loading (signature, map, build)'),
    10: ('AL_CAL', 'calibration not read (or it is mandatory and missing)'),
    11: ('AL_BUSY', 'the loader is busy (a start, an FPGA design load or a question on the screen is in progress)'),
    12: ('AL_LOCK_PENDING', 'the power-button lock 0x6C is still active: wait until it is released and retry'),
    13: ('AL_KEY_HELD', 'the power-button key is held by the ESP module (the FPGA design did not load): retry the start with a design '
                        'or ESP_KEY_RELEASE (the device WILL SWITCH OFF; this tool has no such command — `tools/l4/keyrel.py`)'),
    # loader 2.5.0, stock-patch start (the stock-patch design §6)
    14: ('AL_SP_FPGA', 'the chip does not hold the factory FPGA design: switch the device off and on, then start the variant'),
    15: ('AL_SP_ISO', 'an .iso file in the disk root (the factory program would install it) or the root cannot be read'),
    16: ('AL_SP_STATE', 'unexpected device state (watchdog armed, CSI base or the stock cache routine differs)'),
    17: ('AL_SP_NOR', 'the program header in NOR differs or NOR could not be read'),
    18: ('AL_SP_BASE', 'the installed program is not the base this variant was built for'),
    19: ('AL_SP_ROW', 'a row of PATCH.DAT does not match the installed program (old bytes differ)'),
    20: ('AL_SP_RESULT', 'the patched program does not have the expected checksum'),
}
# ESP_* refusal / Wi-Fi channel admission (loader/src/ldr_wifi.h)
WL_DETAIL_DENY = 32
# APP_LIST: status byte (keyrel.py)
LIST_STATUS = {0: 'loader menu', 1: 'not the menu (a start is in progress or stock mode)', 5: 'the last start was refused', 6: 'module key pressed, a decision is needed'}
# GET_INFO +8, capability bits (per the loader spec, l2/esp_proto, l4/keyrel)
CAPS = {18: 'LOADER_UPDATE (loader update)', 19: 'ESP_* (module through the loader)', 20: 'APP_DELETE (deletion with a question on the screen)',
        21: 'ESP_KEY_RELEASE (release the key)'}
E_NAMES = {3: 'unknown command', 4: 'invalid argument', 5: 'not supported', 7: 'busy', 8: 'wrong state', 13: 'outside the allowed area'}


def al_text(detail, text=''):
    """AL_* → string. "ESP does not answer" gets a hint about 20 s."""
    name, what = AL.get(detail, ('AL_%d' % detail, 'reason number %d (not in the PC table)' % detail))
    s = '%s (%d): %s' % (name, detail, what)
    if text:
        s += ' — loader: "%s"' % text
    if 'ESP does not answer' in text or 'ESP silent' in text or 'no answer to ARM' in text:
        s += ('. Module channel not ready: the module brings up the channel to the processor ~20 s after the device is switched on — wait and retry '
              '(`esp` shows whether the channel is up)')
    return s


def device_error_text(e):
    """Loader DeviceError → string with an explanation."""
    st, det, txt = e.status, e.detail, e.text
    if det == WL_DETAIL_DENY and st in (8, 13):
        return 'not accepted over Wi-Fi: %s. This command is only over USB or through the module HTTP' % (txt or 'Wi-Fi channel admission')
    if st == 8 and det in AL and (det != 0):
        return al_text(det, txt)
    return 'loader refusal: %s (%d)%s%s' % (E_NAMES.get(st, 'status'), st, ', reason %d' % det if det else '', ': ' + txt if txt else '')
