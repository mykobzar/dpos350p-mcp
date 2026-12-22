"""M0-V: the "pins" gate record (pin-check gate rule) - machine-readable form for the installer.

FORMAT - PROPOSAL by the task author (no file of this kind existed in the project before), JSON:
  {"gate": "pins",
   "entries": [{"file": "dposesp.bin", "sha256": "<64 hex>", "version": "0.14.0",   # version - optional, checked if present
                "pins_gate": "pass", "discrepancies": 0,
                "report": "<report> §…",                                               # where the "Pin check" section is - for people
                "exception_model_test": true}]}                                        # (b'): the model test of the exception passed on this build
The record is written after the pin check has passed; the installer only reads it. No record, different hash, gate not "pass", discrepancies != 0 - refusal."""
import json


class GateError(Exception):
    pass


def load(path):
    try:
        with open(path) as f:
            doc = json.load(f)
    except (OSError, ValueError) as e:
        raise GateError('"pins" gate record cannot be read: %s' % e) from None
    if not isinstance(doc, dict) or doc.get('gate') != 'pins' or not isinstance(doc.get('entries'), list):
        raise GateError('"pins" gate record: expected {"gate":"pins","entries":[…]}')
    return doc


def check(doc, img, need_model):
    """-> the found entry or GateError."""
    es = [e for e in doc['entries'] if isinstance(e, dict) and str(e.get('sha256', '')).lower() == img.sha256]
    if not es:
        raise GateError('the "pins" gate record has no image hash %s: the step does not start (pin-check gate rule)' % img.sha256)
    if len(es) > 1:
        raise GateError('the "pins" gate record has several entries for hash %s' % img.sha256)
    e = es[0]
    if e.get('pins_gate') != 'pass' or type(e.get('discrepancies')) is not int or e.get('discrepancies') != 0:
        raise GateError('"pins" gate for %s: pins_gate=%r, discrepancies=%r - "pass" and 0 required' % (
            img.sha256[:12], e.get('pins_gate'), e.get('discrepancies')))
    if 'version' in e and e['version'] != img.version:
        raise GateError('version in the gate record %r, in the image %r' % (e['version'], img.version))
    if need_model and e.get('exception_model_test') is not True:
        raise GateError('no exception_model_test=true mark: the model test of the exception is not recorded for this build (rule (b\'))')
    return e
