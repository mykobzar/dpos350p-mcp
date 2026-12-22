"""Device capability description (GET_CAPS 0x0010, JSON; docs/45 §0.2) → what the app can do and how to encode commands.

If the device does not support GET_CAPS yet (the bare app answers E_UNKNOWN_CMD) → `fallback_caps` from GET_INFO: only the P3 stream
(pattern/buffer/synth, CSI with caps bit 18) and state. MCP refuses everything else with a clear reason.

Commands in the description (`commands`): name → {"cmd": number, "params": [field…], "reply": [field…], "doc": text}.
Field: {"name", "type": u8|u16|u32|u64|i8|i16|i32|f32, "min", "max", "values": [...] (list of allowed values),
"enum": [...] (names → index), "default", "unit", "doc"}. Payload — fields in a row, LE, no alignment.
"""
import json
import struct

TYPES = {'u8': 'B', 'u16': 'H', 'u32': 'I', 'u64': 'Q', 'i8': 'b', 'i16': 'h', 'i32': 'i', 'f32': 'f'}

# Queue 1 modes (docs/51) and the commands they need (docs/45 §0.3). Mode name → (what it is, required commands).
MODES = {
    'P1': ('frame from the FPGA', ('FRAME_ARM', 'FRAME_STAT', 'FRAME_READ')),
    'P2': ('deep record into processor memory', ('DEEP_START', 'DEEP_STOP', 'DEEP_STAT', 'DEEP_READ')),
    'P3': ('continuous stream', ('STREAM_OPEN', 'STREAM_CLOSE')),
    'P4': ('averaging and equivalent-time sampling', ('ACCUM_START', 'ACCUM_STAT', 'ACCUM_READ')),
}
SETTINGS = {'channel': 'CH_SET', 'timebase': 'TB_SET', 'trigger': 'TRIG_SET', 'trigger_force': 'TRIG_FORCE',
            'trigger_stat': 'TRIG_STAT', 'measure': 'MEAS_READ', 'xform': 'XFORM_SET'}
STREAM_SOURCES = {'pattern': 0, 'buffer': 1, 'synth': 2, 'csi': 3}
STREAM_CODECS = {'raw': 0, 'rice': 1, 'rice-fpga': 3}
CAP_FPGA_CSI = 18                                # GET_INFO.caps bit 18 (fw/core/esp_link.c)


class CapsError(ValueError):
    """Parameters outside the description or a missing capability — text for the user."""


def parse_caps(raw):
    """GET_CAPS reply (JSON bytes) → dict. Minimal format check."""
    try:
        c = json.loads(bytes(raw).decode('utf-8'))
    except (UnicodeDecodeError, ValueError) as e:
        raise CapsError('GET_CAPS: not JSON (%s)' % e) from None
    if not isinstance(c, dict):
        raise CapsError('GET_CAPS: a JSON object was expected')
    c.setdefault('v', 1)
    c.setdefault('commands', {})
    c.setdefault('modes', {})
    for name, d in c['commands'].items():
        if not isinstance(d, dict) or 'cmd' not in d:
            raise CapsError('GET_CAPS: command %s without a cmd number' % name)
        for f in d.get('params', []) + d.get('reply', []):
            if f.get('type') not in TYPES:
                raise CapsError('GET_CAPS: %s.%s: type %r' % (name, f.get('name'), f.get('type')))
    return c


def fallback_caps(info=None):
    """Without GET_CAPS: what the bare app can do now (fw/core/stream.c, esp_link.c)."""
    csi = bool(info is not None and info.caps >> CAP_FPGA_CSI & 1)
    src = ['pattern', 'buffer', 'synth'] + (['csi'] if csi else [])
    build = info.plugin_build.rstrip(b'\0').decode('ascii', 'replace') if info is not None else None
    return {'v': 0, 'fallback': True, 'core': build,
            'proto': '%d.%d' % (info.proto_major, info.proto_minor) if info is not None else None,
            'battery': True, 'cal': {'present': False},
            'modes': {'P3': {'sources': src, 'codecs': ['raw', 'rice'] + (['rice-fpga'] if csi else []),
                             'transports': ['usb', 'wifi']}},
            'commands': {}}


def has_mode(caps, mode):
    """→ (yes/no, reason). A mode is present if described in modes and all its commands are present (P3 — the stream commands are built in)."""
    title, need = MODES[mode]
    if mode not in (caps.get('modes') or {}):
        if caps.get('fallback'):
            return False, ('mode %s (%s): the app on the device does not answer GET_CAPS — so far it can only do the P3 stream '
                           'and state' % (mode, title))
        return False, 'mode %s (%s): the device does not describe it in GET_CAPS — the app cannot do it yet' % (mode, title)
    if mode == 'P3':
        return True, ''
    miss = [n for n in need if n not in caps.get('commands', {})]
    if miss:
        return False, 'mode %s is described, but commands %s are missing in GET_CAPS' % (mode, ', '.join(miss))
    return True, ''


def command(caps, name):
    """Command description by name → dict; CapsError with a clear reason if it is missing."""
    d = (caps.get('commands') or {}).get(name)
    if d is None:
        why = ('the app does not answer GET_CAPS (old core)' if caps.get('fallback')
               else 'the device does not describe it in GET_CAPS')
        raise CapsError('command %s unavailable: %s' % (name, why))
    return d


def _check(field, v):
    """User value → wire number (enum, index_of, add), with a min/max/values check."""
    n = field['name']
    if 'enum' in field:
        names = field['enum']
        if isinstance(v, str):
            if v not in names:
                raise CapsError('%s: %r — allowed %s' % (n, v, ', '.join(map(str, names))))
            return names.index(v)
        if not isinstance(v, int) or not 0 <= v < len(names):
            raise CapsError('%s: %r — allowed %s' % (n, v, ', '.join(map(str, names))))
        return v
    if 'index_of' in field:
        lst = field['index_of']
        if isinstance(v, float) and v.is_integer():
            v = int(v)
        if v not in lst:
            raise CapsError('%s: %r — allowed %s%s' % (n, v, ', '.join(map(str, lst)),
                                                        ' ' + field['unit'] if field.get('unit') else ''))
        return lst.index(v)
    if 'values' in field and v not in field['values']:
        raise CapsError('%s: %r — allowed %s' % (n, v, ', '.join(map(str, field['values']))))
    if field['type'] == 'f32':
        v = float(v)
    else:
        if isinstance(v, float) and v.is_integer():
            v = int(v)
        if not isinstance(v, int):
            raise CapsError('%s: an integer is needed, not %r' % (n, v))
    if 'min' in field and v < field['min'] or 'max' in field and v > field['max']:
        raise CapsError('%s: %r outside %s…%s%s' % (n, v, field.get('min', '−∞'), field.get('max', '∞'),
                                                ' ' + field['unit'] if field.get('unit') else ''))
    v = v + field.get('add', 0)
    if field['type'] != 'f32':
        lo, hi = _int_range(field['type'])
        if not lo <= v <= hi:
            raise CapsError('%s: %r outside type %s' % (n, v, field['type']))
    return v


RATE_MAX_KSPS = 1_000_000                        # upper limit if the device did not describe it


def check_rate(caps, rate_ksps):
    """Sample rate before sending TB_SET (docs/53 §1): the range from GET_CAPS
    clock.rate_ksps (min/max; old core — a list); above 1 000 000 kS/s is not supported (data unreliable; the
    above_1g flag is gone). CapsError — a clear refusal. → warnings (list of strings) for the reply."""
    if rate_ksps is None:
        return []
    clk = caps.get('clock') or {}
    rng = clk.get('rate_ksps')
    if isinstance(rng, list):                         # core before T-033: only a list
        if rate_ksps not in rng:
            raise CapsError('rate_ksps: %r — the device supports only %s kS/s (old core)' % (rate_ksps, ', '.join(map(str, rng))))
        return []
    lo, hi = (rng or {}).get('min', 800_000), min((rng or {}).get('max', RATE_MAX_KSPS), RATE_MAX_KSPS)
    if not isinstance(rate_ksps, int) or not lo <= rate_ksps <= hi:
        raise CapsError('rate_ksps: %r outside %d…%d kS/s (ADC clock %d…%d MHz); above %d is not supported (data '
                        'unreliable), below — by rate reduction (stage 1.6)'
                        % (rate_ksps, lo, hi, lo // 10_000, hi // 10_000, RATE_MAX_KSPS))
    return []


def _int_range(t):
    bits = int(t[1:])
    return (0, (1 << bits) - 1) if t[0] == 'u' else (-(1 << bits - 1), (1 << bits - 1) - 1)


def user_params(desc):
    """Names of the parameters set by the user (without const and mask_of)."""
    return [f['name'] for f in desc.get('params', []) if 'const' not in f and 'mask_of' not in f]


def pack_params(desc, values):
    """values: dict name → value. Omitted ones: default (or keep — "do not change"), a mask_of field — 0 and its mask bit
    cleared; optional — not sent, and with group — the whole group is sent if at least one of its fields is set; otherwise an error.
    const — always its own value. Extra names are an error."""
    values = dict(values or {})
    fields = desc.get('params', [])
    extra = set(values) - set(user_params(desc))
    if extra:
        raise CapsError('unknown parameters: %s (available: %s)' % (', '.join(sorted(extra)),
                                                                   ', '.join(user_params(desc)) or 'none'))
    masked = {m for f in fields for m in f.get('mask_of', [])}
    groups = {f['group'] for f in fields if f.get('group') and f['name'] in values}
    out = b''
    for f in fields:
        if f.get('optional') and not (f['name'] in values or f.get('group') in groups):
            continue                                  # not set (or the whole group is not set) — not sent
        fmt = '<' + TYPES[f['type']]
        if 'const' in f:
            out += struct.pack(fmt, f['const'])
        elif 'mask_of' in f:
            out += struct.pack(fmt, sum(1 << i for i, m in enumerate(f['mask_of']) if m in values))
        elif f['name'] in values:
            out += struct.pack(fmt, _check(f, values[f['name']]))
        elif 'keep' in f:
            out += struct.pack(fmt, f['keep'])
        elif 'default' in f:
            out += struct.pack(fmt, _check(f, f['default']))
        elif f['name'] in masked:
            out += struct.pack(fmt, 0)
        else:
            raise CapsError('parameter %s not set' % f['name'])
    return out


def unpack_reply(desc, payload):
    """Reply by the reply description → dict (enum — as names, index_of — as values, add is subtracted; "_…" fields are hidden);
    tail: reply_tail = text → '_text', otherwise '_tail_hex'."""
    out, off = {}, 0
    for f in desc.get('reply', []):
        fmt = '<' + TYPES[f['type']]
        sz = struct.calcsize(fmt)
        if off + sz > len(payload):
            out['_short'] = True
            break
        v = struct.unpack_from(fmt, payload, off)[0]
        off += sz
        if f['name'].startswith('_'):
            continue
        if 'enum' in f and isinstance(v, int) and 0 <= v < len(f['enum']):
            v = f['enum'][v]
        elif 'index_of' in f and isinstance(v, int) and 0 <= v < len(f['index_of']):
            v = f['index_of'][v]
        elif 'add' in f:
            v -= f['add']
        out[f['name']] = v
    if off < len(payload):
        tail = bytes(payload[off:])
        if desc.get('reply_tail') == 'text':
            out['_text'] = tail.decode('utf-8', 'replace')
        elif desc.get('reply_tail') == 'json':
            out['_json'] = json.loads(tail.decode('utf-8', 'replace'))
        else:
            out['_tail_hex'] = tail.hex()
    return out


def design_info(caps):
    """The `design` section of GET_CAPS (per the protocol spec; P-8): design kind and build, decoding of the capability table. → dict or None (old core:
    no design family). Unknown keys are passed through as is."""
    d = caps.get('design')
    if not isinstance(d, dict):
        return None
    if not d.get('admitted', True):
        return dict(admitted=False, why=d.get('why'), note=d.get('note'))
    return dict(admitted=True, kind=d.get('kind'), kind_name=d.get('kind_name'), build=d.get('build'), map=d.get('map'),
                part_version=d.get('part_version'), caps=d.get('caps'), state_raw=d.get('state_raw'))


def design_modes(caps):
    """The `modes` section of the design family (per the protocol spec): name → {available, reason, need_design, detail}. An unavailable mode carries the reason and
    the design it needs (need_design); without `design` in the reply — empty (old core modes — has_mode)."""
    if not isinstance(caps.get('design'), dict):
        return {}
    out = {}
    for k, v in (caps.get('modes') or {}).items():
        if isinstance(v, dict) and 'available' in v:
            out[k] = {a: b for a, b in v.items() if b is not None}
    return out


def need_design(caps, mode):
    """Design-family mode unavailable → (reason text, what is needed) for the refusal; available or not described → None."""
    m = design_modes(caps).get(mode)
    if m is None or m.get('available'):
        return None
    return m.get('reason') or 'mode %s unavailable on the running design' % mode, m.get('need_design')


def describe(caps):
    """Short summary for the user: what is there and what is not."""
    modes = {m: dict(zip(('available', 'reason'), has_mode(caps, m))) for m in MODES}
    for m in modes:
        modes[m]['title'] = MODES[m][0]
        if not modes[m]['reason']:
            del modes[m]['reason']
    if isinstance(caps.get('design'), dict):           # design family (C1TEST): the old core's P1–P4 modes are not its own
        modes = {m: v for m, v in modes.items() if m in (caps.get('modes') or {})}
    sets = {k: v in (caps.get('commands') or {}) for k, v in SETTINGS.items()}
    out = dict(source='fallback (no GET_CAPS)' if caps.get('fallback') else 'GET_CAPS v%s' % caps.get('v'),
               core=caps.get('core'), proto=caps.get('proto'), fpga=caps.get('fpga'), cal=caps.get('cal'),
               modes=modes, settings=sets, inputs=caps.get('inputs'), clock=caps.get('clock'),
               trigger=caps.get('trigger'), transports=caps.get('transports'),
               stream=(caps.get('modes') or {}).get('P3'), commands=sorted((caps.get('commands') or {}).keys()))
    di = design_info(caps)
    if di is not None:
        out.update(app=caps.get('app'), app_version=caps.get('app_version'), design=di, design_modes=design_modes(caps),
                   sample_rates=caps.get('sample_rates'), designs_available=caps.get('designs_available'),
                   series=('SERIES_ARM' in (caps.get('commands') or {})))
    return out
