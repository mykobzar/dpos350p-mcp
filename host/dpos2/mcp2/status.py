"""GET_STATUS of the bare app (40 B, fw/core/esp_link.c C_GET_STATUS): frame (ms/20), battery, battery protection."""
import struct

GUARD = {0: 'ok', 1: 'low', 2: 'streams_stopped'}
GUARD_TEXT = {0: 'normal',
              1: 'low charge (2/10): put it on charge',
              2: 'charge 1/10 held for 30 s: streams stopped and will not start until charged (≥ 3/10)'}


def parse_status(p):
    """→ dict: uptime_s, battery_level (0…10, lradc table), battery_guard (name), caveats."""
    p = bytes(p)
    if len(p) < 18:
        raise ValueError('GET_STATUS: %d B, expected ≥ 18' % len(p))
    frame = struct.unpack_from('<I', p, 0)[0]
    lvl, g = p[16], p[17]
    out = dict(uptime_s=round(frame * 0.02, 1), battery_level=lvl, battery_of=10,
               battery_guard=GUARD.get(g, 'unknown(%d)' % g), battery_text=GUARD_TEXT.get(g, 'unknown state'))
    if len(p) >= 40:                                  # v2 (docs/45 §0.3, fw/core/esp_link.c): in the layout `21`
        busy = p[15]
        out['settings_seq'] = struct.unpack_from('<I', p, 4)[0]
        out['running'] = [n for i, n in enumerate(('P1', 'P2', 'P3', 'P4')) if busy >> i & 1]
        out['channels_on'] = [c for c in (1, 2) if struct.unpack_from('<I', p, 20)[0] >> (c - 1) & 1]
        msa = struct.unpack_from('<Q', p, 28)[0]
        out['sample_rate'] = msa / 1000 if msa else None
        t = struct.unpack_from('<h', p, 38)[0]
        out['esp_temp_c'] = None if t == -0x8000 else t / 10
        mv, pct, bf, mn, mvc = (struct.unpack_from('<H', p, 18)[0], p[24], p[25], struct.unpack_from('<H', p, 26)[0],
                                struct.unpack_from('<H', p, 36)[0])
        if mv:                                        # docs/64: core with battery estimate
            out['battery_mv'] = mv
            out['battery_mv_rest'] = mvc
            out['battery_pct'] = None if pct == 255 else pct
            out['battery_minutes_left'] = None if mn == 0xFFFF else mn
            out['charging'] = bool(bf & 1)
            out['on_pc_not_charging'] = bool(bf & 2) and not bf & 1
    if len(p) >= 60:                                  # docs/54 §4b: byte 59 — /cal applied (bit 7 verified, bit 6 different rate)
        c = p[59]
        out['calibration_applied'] = dict(state={0: 'not yet', 1: 'applied', 2: 'skipped', 3: 'error', 4: 'partial'}
                                          .get(c & 7, 'unknown(%d)' % (c & 7)), verified=bool(c & 0x80),
                                          other_rate=bool(c & 0x40))
        out['clk0_unknown'] = bool(c & 0x20)          # W-3: MS5351M did not confirm even 95 MHz — clock unknown
    cav = ['battery_level — level 0…10 by % charge (Li-ion curve by voltage; ADC 6 bits, step ~33 mV — accuracy ±5–10 %)']
    if out.get('on_pc_not_charging'):
        cav.append('device on the PC: it does NOT charge from the computer USB (needs a 12 V QC charger)')
    if lvl <= 2 or g:
        cav.append('battery: %s — do not start long streams or records' % out['battery_text'])
    if out.get('calibration_applied', {}).get('other_rate'):
        cav.append('calibration was taken at a different sample rate (the nearest one): delays and the ADC table may not fit; '
                   'which one — SETTINGS_GET calibration_applied.cal_rate_hz')
    if out.get('clk0_unknown'):
        cav.append('ADC clock unknown: MS5351M did not confirm the write (even 95 MHz) — CSI stream and P2 record are forbidden; '
                   'repeat TB_SET or power the device off/on')
    out['caveats'] = cav
    return out
