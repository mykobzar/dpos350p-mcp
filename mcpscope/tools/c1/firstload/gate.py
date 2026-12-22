"""C1-V: record of the passed "pins" gate for an FPGA design build ("the record is bound to the file"; the first-load scenario
refuses if the checksum is not among the records).

FORMAT. It continues the gate record format of the ESP module firmware (`mcpscope/tools/m0/gate.py`: {"gate": "pins",
"entries": [...]}, fields `sha256`, `pins_gate`, `discrepancies`), so that the subproject has a single gate record; for FPGA designs it adds:

  {"gate": "pins",
   "entries": [{"kind": "fpga",                        # build kind: only "fpga" records are valid for a design (M0 records have no kind)
                "file": "s.bin",                       # FPGA design file name — for people
                "sha256": "<64 hex>",                  # checksum of the design file that goes to the device
                "usercode": "0x0000C300",              # build USERCODE: after the load it is compared with the one read over JTAG
                "pins_gate": "pass", "discrepancies": 0,
                "author": {"discrepancies": 0, "tool_sha256": "<64 hex>"},   # "author check and independent re-check,
                "review": {"discrepancies": 0, "tool_sha256": "<64 hex>"},   #  each with their own run on their own build"
                "report": "<report>.md §Pin check"}]}                     # where the section is — for people

The record is written after review (the gate comes in cycle order); the check tool (`pins/pincheck.py --json`) gives
the numbers for the `author`/`review` fields; the first-load scenario only reads. No "fpga" record with this checksum, more than one
record with it, gate not "pass", discrepancies not 0 (overall, author check or re-check), no USERCODE — refusal BEFORE contacting the module."""
import json
import re


class GateError(Exception):
    pass


def load(path):
    try:
        with open(path, encoding='utf-8') as f:
            doc = json.load(f)
    except (OSError, ValueError) as e:
        raise GateError('"pins" gate record cannot be read: %s' % e) from None
    if not isinstance(doc, dict) or doc.get('gate') != 'pins' or not isinstance(doc.get('entries'), list):
        raise GateError('"pins" gate record: expected {"gate": "pins", "entries": [...]}')
    return doc


def _zero(v):
    return type(v) is int and v == 0


def check(doc, sha256, stage='full'):
    """→ the record (dict) for the FPGA design file with checksum sha256, or GateError.

    stage='full' (default; the first-load scenario uses only this): gate "pass", 0 discrepancies for the author check AND the independent re-check.
    stage='author' (F1-S; only the app build build.py --design-gate-author and its gates, NOT the first load and NOT
    installation): the author's record before review — "pass-author" (like the L4 gate record before review) or "pass", 0 discrepancies for
    the author; the review field is not required. From the record the app build takes only the USERCODE (build number and design file name in
    the folder) — the C1TEST folder does not depend on the record stage (test test_gate_stage.py)."""
    if stage not in ('full', 'author'):
        raise GateError('stage %r: only full or author' % stage)
    sha256 = sha256.lower()
    es = [e for e in doc['entries'] if isinstance(e, dict) and str(e.get('sha256', '')).lower() == sha256]
    if not es:
        raise GateError('checksum of the FPGA design file %s is not among the passed "pins" gate records: the first load does not start'
                        % sha256)
    es = [e for e in es if e.get('kind') == 'fpga']
    if not es:
        raise GateError('checksum %s… is present, but not in a record of kind "fpga" (FPGA design)' % sha256[:12])
    if len(es) > 1:
        raise GateError('several records of kind "fpga" for checksum %s…' % sha256[:12])
    e = es[0]
    ok_gate = ('pass',) if stage == 'full' else ('pass', 'pass-author')
    if e.get('pins_gate') not in ok_gate or not _zero(e.get('discrepancies')):
        raise GateError('"pins" gate for %s…: pins_gate=%r, discrepancies=%r — %s and 0 are required' % (
            sha256[:12], e.get('pins_gate'), e.get('discrepancies'), ' or '.join('"%s"' % g for g in ok_gate)))
    for who in (('author', 'review') if stage == 'full' else ('author',)):
        r = e.get(who)
        if not isinstance(r, dict) or not _zero(r.get('discrepancies')):
            raise GateError('"pins" gate for %s…: no "%s" check with 0 discrepancies (both the author check and the independent re-check are required)' % (
                sha256[:12], who))
    uc = e.get('usercode')
    if not isinstance(uc, str) or not re.match(r'^0x[0-9A-Fa-f]{1,8}$', uc):
        raise GateError('"pins" gate for %s…: no build USERCODE (needed for the check after the load)' % sha256[:12])
    return e
