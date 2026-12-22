"""C1-V: check of an FPGA design build against our own list — pin-check tool requirements 1–5.

Inputs (all from the `build_std.sh` build folder; Gowin V1.9.12.04):
  rpt  — `impl/pnr/<name>.rpt.txt`: both pin tables (item 2);
  cfg  — `impl/pnr/device.cfg`: chip configuration parameters that actually went into the design file (item 4);
  tcl  — `r.tcl`: parameters the build was run with (item 4);
  cmd  — `impl/pnr/cmd.do`: which pin file the tool took (item 3);
  cst  — copy of the pin file in the build folder (item 3: checksum against the repository `cst`, added lines — against the allowed list);
  design — the design file that goes to the device (`impl/pnr/<name>.bin`): its sha256 is printed (item 5).
Each discrepancy is a line in the list; an empty list — 0 discrepancies. A parse error is a discrepancy too (check not performed)."""
import difflib
import os
import re

from . import pinlist as PL
from . import report as R

PART = 'GW1N-LV9EQ176C6/I5'            # build_std.sh: set_device … GW1N-LV9EQ176C6/I5

# Allowed added lines of the pin file — group placement, not pins (item 3; build_std.sh, the line with GRP_LOC):
# K1-V (gate review): the former GROUP / GRP_LOC (build_std.sh scope9, GRP) are no longer allowed — the only allowed tail
# of the pin file is loc (INS_LOC of the PE0 clock cells, below); an appended GROUP/GRP_LOC is a discrepancy.
ALLOWED_CST_ADD = []

# K1-V: placement of the PE0 clock cells (pa, pb, gate ck, v1 — mcb_out) — a separate file loc.cst, the build appends it to the end of the pin file
# (build_f1.sh / build_f2.sh, LOC=1). The pin part — byte for byte the repository file; the tail — only INS_LOC lines of these cells, one
# per cell; IO_LOC, IO_PORT and any other lines in the tail are a discrepancy. Checksum of the tail — loc_sha256 (gate record).
# F2-N: also the bus 6 clock half-select cells on OSER4 (mcb_rx.v, block ck[6].o4: rp, rn, a4_k, b4_k, LUT4 sl[k].u) — file
# fpga/fast/loc_o4.cst (FAST only, build_f2.sh); placement — also logic only (the same rows and columns).
LOC_CELLS = ('u/out/ff/pa_s0', 'u/out/ff/pb_s0', 'u/out/ff/ck_Z_s', 'u/out/ff/v1_s0',
             'u/rx/ck[6].o4.rp_s0', 'u/rx/ck[6].o4.rn_s0', 'u/rx/ck[6].o4.a4_k_s0', 'u/rx/ck[6].o4.b4_k_s0', 'u/rx/ck[6].o4.sl[k].u')
LOC_LINE = re.compile(r'^INS_LOC "(u/out/ff/(?:pa_s0|pb_s0|ck_Z_s|v1_s0)|u/rx/ck\[6\]\.o4\.(?:rp_s0|rn_s0|[ab]4_[0-3]_s0|sl\[[0-3]\]\.u))" '
                      r'R(\d{1,2})C(\d{1,2})\[[0-3]\]\[[AB]\];$')
# placement — logic cells only: rows 2…27, columns 2…46 (GW1N-9: row 1 and the last row, column 1 and the last one are pins, IOB)
LOC_ROWS, LOC_COLS = (2, 27), (2, 46)


def _loc(tail, bad, info):
    info['loc_sha256'] = PL.hashlib.sha256(tail).hexdigest()
    info['loc_lines'] = []
    lines = tail.decode('latin-1').split('\n')
    if lines[-1] == '':
        lines.pop()
    else:
        bad.append('loc (tail of the pin file): no newline at the end')
    seen = set()
    for ln in lines:
        m = LOC_LINE.match(ln)
        if not m:
            bad.append('loc (tail of the pin file): line not in the allowed list (only INS_LOC of cells %s): %r'
                       % (', '.join(LOC_CELLS), ln))
            continue
        r, c = int(m.group(2)), int(m.group(3))
        if not (LOC_ROWS[0] <= r <= LOC_ROWS[1] and LOC_COLS[0] <= c <= LOC_COLS[1]):
            bad.append('loc (tail of the pin file): placement R%dC%d outside logic (rows %d…%d, columns %d…%d): %r'
                       % (r, c, LOC_ROWS[0], LOC_ROWS[1], LOC_COLS[0], LOC_COLS[1], ln))
        if m.group(1) in seen:
            bad.append('loc (tail of the pin file): cell %s placed twice' % m.group(1))
        seen.add(m.group(1))
        info['loc_lines'].append(ln)


# item 4: "service pins as regular" — only the four that are in build_std.sh:88-91; JTAG, RECONFIG_N (and the rest) — not.
GPIO_OPTS_ALLOWED = {'use_sspi_as_gpio': '1', 'use_mspi_as_gpio': '1', 'use_ready_as_gpio': '1', 'use_done_as_gpio': '1'}
# Other set_option that build_std.sh sets (or may set via the variables GOAL, MAP, GFREQ, REPL) and that do not concern pins.
TCL_OPTS_FREE = {'top_module', 'output_base_name', 'oreg_in_iob', 'ioreg_in_iob', 'user_code', 'place_option', 'route_option',
                 'opt_goal', 'map_option', 'global_freq', 'replicate_resources'}
TCL_OPTS_FIXED = {'bit_security': '0'}
# device.cfg of the reference build (build_std.sh, scope9 V=0, `mcpscope/ref/c1/c/scope9_c300/device.cfg`); user_code — any.
CFG_REF = {
    'JTAG regular_io': 'false', 'SSPI regular_io': 'true', 'MSPI regular_io': 'true', 'READY regular_io': 'true',
    'DONE regular_io': 'true', 'I2C regular_io': 'false', 'RECONFIG_N regular_io': 'false', 'CRC_check': 'true',
    'compress': 'false', 'encryption': 'false', 'security_bit_enable': 'false', 'bsram_init_fuse_print': 'true',
    'background_programming': 'off', 'secure_mode': 'false', 'program_done_bypass': 'false', 'wake_up': '0',
    'format': 'binary', 'power_on_reset_monitor': 'true', 'multiboot_spi_flash_address': '0x00000000', 'vccx': '3.3',
    'vcc': '1.2', 'unused_pin': 'default',
}
CFG_FREE = {'user_code'}


def _pins(rep, bad, drive=None):
    P = PL.PINS
    # P-5 Z1 / P-6 Z2: pin file 12 or 24 mA — only the ADC clocks have this drive, the others as before
    dv = {n: str(drive) for n in PL.ADC_CLK_PINS} if drive else {}
    by_port = {p.port: p for p in P.values() if p.described}
    # --- port table
    seen = {}
    for r in rep.ports:
        w = '%s (port %s, row %d)' % (R.PORT_T, r['port'], r['line'])
        p = by_port.get(r['port'])
        if p is None:
            bad.append('%s: port not in the list — an extra pin %d is described' % (w, r['pin']))
            continue
        if r['port'] in seen:
            bad.append('%s: port repeated' % w)
        seen[r['port']] = r
        if r['pin'] != p.num:
            bad.append('%s: pin %d, list says %d' % (w, r['pin'], p.num))
        if r['constraint'] != 'Y':
            bad.append('%s: placement not from the pin file (Constraint=%s)' % (w, r['constraint']))
        _attrs(w, r, p, bad, dv.get(p.num))
    for port, p in by_port.items():
        if port not in seen:
            bad.append('%s: port %s (pin %d) is not in the report' % (R.PORT_T, port, p.num))
    # --- table of all package pins
    got = {}
    for r in rep.package:
        w = '%s (pin %d, row %d)' % (R.PKG_T, r['pin'], r['line'])
        if r['pin'] in got:
            bad.append('%s: pin repeated' % w)
            continue
        got[r['pin']] = r
        p = P.get(r['pin'])
        if p is None:
            bad.append('%s: pin not in the list of 148 I/O pins' % w)
            continue
        if p.described:
            if r['signal'] != p.port:
                bad.append('%s: signal "%s", list says "%s"' % (w, r['signal'], p.port))
            _attrs(w, r, p, bad, dv.get(p.num))
            continue
        # undescribed pin: no design signal, not an output
        if r['signal'] != '-':
            bad.append('%s: described in the design by signal "%s", per the list it is not described (%s)' % (w, r['signal'], p.src))
        if p.cfg and not r['cfg'].startswith(p.cfg):
            bad.append('%s: service function "%s", expected "%s" (a service pin given away as a regular one?)' % (w, r['cfg'], p.cfg))
        if p.num == PL.TDO_PIN and r['dir'] == 'out' and r['cfg'] == 'TDO':
            pass                                           # an output of the JTAG port itself, not a design signal
        elif r['dir'] != 'in':
            bad.append('%s: direction "%s", an undescribed pin is input only (%s)' % (w, r['dir'], p.src))
        if r['type'] != p.type:
            bad.append('%s: type %s, list says %s' % (w, r['type'], p.type))
        if r['pull'] != p.pull:
            bad.append('%s: pull %s, list says %s' % (w, r['pull'], p.pull))
        if p.num != PL.TDO_PIN and r['drive'] != p.drive:
            bad.append('%s: drive %s, list says %s' % (w, r['drive'], p.drive))
    for n in P:
        if n not in got:
            bad.append('%s: pin %d is not in the report' % (R.PKG_T, n))


def _attrs(w, r, p, bad, drive=None):
    if r['dir'] != p.dir:
        bad.append('%s: direction "%s", list says "%s" (%s)' % (w, r['dir'], p.dir, p.src))
    if r['type'] != p.type:
        bad.append('%s: type %s, list says %s' % (w, r['type'], p.type))
    if r['pull'] != p.pull:
        bad.append('%s: pull %s, list says %s' % (w, r['pull'], p.pull))
    want = drive or p.drive
    if r['drive'] != want:
        bad.append('%s: drive %s, list says %s%s' % (w, r['drive'], want, ' (pin file %s mA, P-5 Z1 / P-6 Z2)' % drive if drive else ''))


def _drive(cst_bytes, ref_bytes):
    """P-5 Z1 / P-6 Z2: is the build pin file "repository + DRIVE=<ma> on adc_clk[0…7]" (by itself or with an INS_LOC tail), ma from
    PL.DRIVE_VARIANTS (12, 24)? → (ma, bytes of such a file) or (None, None)."""
    for ma in sorted(PL.DRIVE_VARIANTS):
        d = PL.cst_drive(ref_bytes, ma) if ref_bytes else None
        if d and (cst_bytes == d or (cst_bytes.startswith(d) and b'INS_LOC' in cst_bytes[len(d):])):
            return ma, d
    return None, None



def _user_codes(cfg_text, tcl_text):
    """user_code from device.cfg (normalised "0x0x…" → "0x…") and r.tcl; a parse error — None (caught by check below)."""
    try:
        uc = R.parse_cfg(cfg_text).get('user_code')
        opts, _ = R.parse_tcl(tcl_text)
    except R.ReportError:
        return None, None
    if isinstance(uc, str) and uc.lower().startswith('0x0x'):
        uc = '0x' + uc[4:]
    tu = [v for n, v, _ in opts if n == 'user_code']
    return uc, (tu[0] if len(tu) == 1 else None)


def _cst(cst_bytes, ref_bytes, bad, info, loc_bytes=None, drive=None):
    info['cst_sha256'] = PL.hashlib.sha256(cst_bytes).hexdigest()
    info['cst_added'] = []
    if info['cst_sha256'] == (PL.DRIVE_VARIANTS[drive][1] if drive else PL.CST_SHA256):
        if loc_bytes is not None:
            bad.append('the build folder has loc.cst, but the build pin file is without it')
        return
    if not drive and PL.hashlib.sha256(ref_bytes).hexdigest() != PL.CST_SHA256:   # for 12/24 mA — checked in check
        bad.append('the repository pin file (%s) itself is changed: sha256 is not %s' % (PL.CST_PATH, PL.CST_SHA256))
    if ref_bytes and cst_bytes.startswith(ref_bytes) and b'INS_LOC' in cst_bytes[len(ref_bytes):]:   # K1-V: pins + loc
        tail = cst_bytes[len(ref_bytes):]
        _loc(tail, bad, info)
        if loc_bytes is not None and loc_bytes != tail:
            bad.append('loc.cst of the build folder is not equal to the tail of the build pin file')
        return
    if loc_bytes is not None:
        bad.append('the build folder has loc.cst, but the build pin file is not "pin file + loc"')
    a = ref_bytes.decode('latin-1').splitlines()
    b = cst_bytes.decode('latin-1').splitlines()
    for op in difflib.SequenceMatcher(a=a, b=b, autojunk=False).get_opcodes():
        tag, i1, i2, j1, j2 = op
        if tag == 'equal':
            continue
        for k, ln in enumerate(a[i1:i2]):
            bad.append('build pin file: removed or changed line cst:%d %r' % (i1 + k + 1, ln))
        for ln in b[j1:j2]:
            if tag == 'insert' and any(rx.match(ln.strip()) for rx in ALLOWED_CST_ADD):
                info['cst_added'].append(ln)
            else:
                bad.append('build pin file: added line not in the allowed list: %r' % ln)


def _params(cfg, tcl_opts, tcl_other, bad, info):
    info['user_code'] = cfg.get('user_code')
    for k, v in CFG_REF.items():
        if k not in cfg:
            bad.append('device.cfg: no parameter "%s" (reference: %s)' % (k, v))
        elif cfg[k] != v:
            bad.append('device.cfg: %s = %s, reference %s' % (k, cfg[k], v))
    for k in cfg:
        if k not in CFG_REF and k not in CFG_FREE:
            bad.append('device.cfg: extra parameter "%s = %s"' % (k, cfg[k]))
    seen = set()
    for name, val, line in tcl_opts:
        if name in seen:
            bad.append('r.tcl:%d: parameter -%s repeated' % (line, name))
        seen.add(name)
        if name in GPIO_OPTS_ALLOWED:
            if val != GPIO_OPTS_ALLOWED[name]:
                bad.append('r.tcl:%d: -%s %s, allowed %s' % (line, name, val, GPIO_OPTS_ALLOWED[name]))
        elif name in TCL_OPTS_FIXED:
            if val != TCL_OPTS_FIXED[name]:
                bad.append('r.tcl:%d: -%s %s, allowed %s' % (line, name, val, TCL_OPTS_FIXED[name]))
        elif name not in TCL_OPTS_FREE:
            bad.append('r.tcl:%d: build parameter -%s %s not in the allowed list' % (line, name, val))
    for name in list(GPIO_OPTS_ALLOWED) + list(TCL_OPTS_FIXED):
        if name not in seen:
            bad.append('r.tcl: no parameter -%s (build_std.sh:88-92)' % name)
    for s, line in tcl_other:
        if not (re.match(r'^set_device -device_version C %s$' % re.escape(PART), s) or re.match(r'^add_file \S+$', s)
                or s == 'run all'):
            bad.append('r.tcl:%d: command not in the build_std.sh order: %r' % (line, s[:80]))


def check(rpt_text, cfg_text, tcl_text, cmd_text, cst_bytes, ref_cst_bytes, design_sha256, loc_bytes=None):
    """→ (list of discrepancies, info). Info: checksums, added cst lines, user_code."""
    bad, info = [], dict(design_sha256=design_sha256)
    try:
        rep = R.Report(rpt_text)
    except R.ReportError as e:
        return ['build report not parsed: %s' % e], info
    if rep.part != PART:
        bad.append('report: chip %s, required %s' % (rep.part, PART))
    # P-5 Z1: pin file 12 mA (DRIVE=12 for the ADC clocks, the rest byte for byte the repository) — only for the numbers in PL.EXP_DRIVE12 and only
    # if the repository file itself is unchanged and gives exactly CST_D12_SHA256; then drive 12 is expected on the eight clocks, for the others — per the list.
    # P-6 Z2: the same for 24 mA — numbers PL.EXP_DRIVE24, checksum CST_D24_SHA256 (PL.DRIVE_VARIANTS); each drive only for its own numbers.
    ma, dd = _drive(cst_bytes, ref_cst_bytes)
    info['cst_drive'] = ma
    info['cst_drive12'] = ma == 12
    info['cst_drive24'] = ma == 24
    if ma is not None:
        _path, dsha, ucs = PL.DRIVE_VARIANTS[ma]
        if PL.hashlib.sha256(ref_cst_bytes).hexdigest() != PL.CST_SHA256:
            bad.append('the repository pin file (%s) itself is changed: sha256 is not %s' % (PL.CST_PATH, PL.CST_SHA256))
        if PL.hashlib.sha256(dd).hexdigest() != dsha:
            bad.append('the %d mA pin file cannot be built from the repository: sha256 is not %s' % (ma, dsha))
        ucc, uct = _user_codes(cfg_text, tcl_text)
        if ucc not in ucs or uct != ucc:
            bad.append('%d mA pin file for build number %s (device.cfg) / %s (r.tcl) — allowed only for %s'
                       % (ma, ucc, uct, ', '.join(ucs)))
    _pins(rep, bad, ma)
    _cst(cst_bytes, dd if ma is not None else ref_cst_bytes, bad, info, loc_bytes, ma)
    try:
        cmd = R.parse_cmd(cmd_text)
        cfg = R.parse_cfg(cfg_text)
        opts, other = R.parse_tcl(tcl_text)
    except R.ReportError as e:
        bad.append(str(e))
        return bad, info
    # the pin file the build ran with is the one given for the check (by name; the content was checked above)
    used = [x for x in (cmd.get('-cst'), rep.cst_path) if x]
    if not used:
        bad.append('neither cmd.do nor the report names the build pin file')
    names = {os.path.basename(x) for x in used}
    if len(names) != 1:
        bad.append('cmd.do and the report name different pin files: %s' % ', '.join(sorted(used)))
    info['cst_used'] = used[0] if used else None
    if cmd.get('-pn') and cmd['-pn'] != PART:
        bad.append('cmd.do: chip %s, required %s' % (cmd['-pn'], PART))
    _params(cfg, opts, other, bad, info)
    if not design_sha256 or not re.match(r'^[0-9a-f]{64}$', design_sha256):
        bad.append('design file checksum not given — the check is not bound to a file')
    return bad, info
