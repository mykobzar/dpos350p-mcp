"""C1-V: reading the Gowin build report — both pin tables (`impl/pnr/<name>.rpt.txt`, sections "Pinout by Port Name" and "All Package
Pins"), build parameters (`impl/pnr/device.cfg`, `r.tcl`), the pin file path (`impl/pnr/cmd.do`, report header).

Format — as written by Gowin V1.9.12.04 (`mcpscope/ref/c1/c/scope9_c300/s.rpt.txt`): table rows separated by "|", the header holds column names.
Parsed by column names, not by numbers: another column order does not break the check, while a missing column is a parse error (error code)."""
import re


class ReportError(Exception):
    """The report cannot be parsed: the check is impossible — this is a refusal, not "0 discrepancies"."""


def _rows(lines, title):
    """Table of section `title` → (header, [rows as dict])."""
    start = None
    for i, ln in enumerate(lines):
        if re.match(r'^\d+\.\s+%s\s*$' % re.escape(title), ln.strip()):
            start = i
            break
    if start is None:
        raise ReportError('the report has no section "%s"' % title)
    hdr, out, i = None, [], start + 1
    while i < len(lines):
        ln = lines[i].rstrip('\n')
        if re.match(r'^\d+\.\s+\S', ln.strip()) and hdr is not None:
            break                                              # next section
        if '|' in ln:
            cells = [c.strip() for c in ln.split('|')]
            if hdr is None:
                hdr = cells
            else:
                if len(cells) != len(hdr):
                    raise ReportError('section "%s", row %d: %d columns, the header has %d' % (title, i + 1, len(cells), len(hdr)))
                out.append(dict(zip(hdr, cells), _line=i + 1))
        i += 1
    if hdr is None:
        raise ReportError('section "%s" has no table' % title)
    return hdr, out


def _need(hdr, names, title):
    miss = [n for n in names if n not in hdr]
    if miss:
        raise ReportError('section "%s": missing columns %s' % (title, ', '.join(miss)))


def _loc(s, where):
    m = re.match(r'^(\d+)/(\d+)$', s)
    if not m:
        raise ReportError('%s: location "%s" is not of the form pin/bank' % (where, s))
    return int(m.group(1))


PORT_T, PKG_T = 'Pinout by Port Name', 'All Package Pins'


class Report:
    def __init__(self, text):
        lines = text.splitlines()
        m = re.search(r'<Physical Constraints File>:\s*(\S+)', text)
        self.cst_path = m.group(1) if m else None
        m = re.search(r'<Part Number>:\s*(\S+)', text)
        self.part = m.group(1) if m else None
        h, rows = _rows(lines, PORT_T)
        _need(h, ['Port Name', 'Loc./Bank', 'Constraint', 'Dir.', 'CFG', 'IO Type', 'Drive', 'Pull Mode'], PORT_T)
        self.ports = []
        for r in rows:
            self.ports.append(dict(port=r['Port Name'], pin=_loc(r['Loc./Bank'], '%s, row %d' % (PORT_T, r['_line'])),
                                   constraint=r['Constraint'], dir=r['Dir.'], cfg=r['CFG'], type=r['IO Type'],
                                   drive=r['Drive'], pull=r['Pull Mode'], line=r['_line']))
        h, rows = _rows(lines, PKG_T)
        _need(h, ['Loc./Bank', 'Signal', 'Dir.', 'CFG', 'IO Type', 'Drive', 'Pull Mode'], PKG_T)
        self.package = []
        for r in rows:
            self.package.append(dict(pin=_loc(r['Loc./Bank'], '%s, row %d' % (PKG_T, r['_line'])), signal=r['Signal'],
                                     dir=r['Dir.'], cfg=r['CFG'], type=r['IO Type'], drive=r['Drive'], pull=r['Pull Mode'],
                                     line=r['_line']))
        if not self.ports or not self.package:
            raise ReportError('empty pin table')


def parse_cfg(text):
    """device.cfg: lines `set KEY = VALUE` → {key: value}; a repeated key is a parse error."""
    out = {}
    for i, ln in enumerate(text.splitlines(), 1):
        s = ln.strip()
        if not s:
            continue
        m = re.match(r'^set\s+(.+?)\s*=\s*(.*?)\s*$', s)
        if not m:
            raise ReportError('device.cfg, line %d is not "set key = value": %r' % (i, s[:60]))
        k = re.sub(r'\s+', ' ', m.group(1))
        if k in out:
            raise ReportError('device.cfg: key "%s" repeated' % k)
        out[k] = m.group(2)
    return out


def parse_tcl(text):
    """r.tcl: lines `set_option -NAME VALUE` → [(name, value, line no.)]; other commands → [(command, line no.)]."""
    opts, other = [], []
    for i, ln in enumerate(text.splitlines(), 1):
        s = ln.strip()
        if not s or s.startswith('#'):
            continue
        m = re.match(r'^set_option\s+-(\S+)\s*(.*)$', s)
        if m:
            opts.append((m.group(1), m.group(2).strip(), i))
        else:
            other.append((s, i))
    return opts, other


def parse_cmd(text):
    """cmd.do (place-and-route parameters): the `-cst` and `-cfg` paths."""
    t = text.split()
    out = {}
    for k in ('-cst', '-cfg', '-pn'):
        if k in t and t.index(k) + 1 < len(t):
            out[k] = t[t.index(k) + 1]
    return out
