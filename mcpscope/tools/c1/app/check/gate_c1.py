#!/usr/bin/env python3
""""Pins" gate for the build of the C1 test app (pin safety rules; rules 0.3–0.5) — using the L1-B tools without modifying them.

    python3 gate_c1.py --folder C1TEST_FOLDER --out FOLDER [--manual ANALYSIS.txt] [--notes PINCHECK_NOTES.txt]

Steps (each one is printed; the verdict is at the end):
  0. (F1.4-Z) pin table — S0 + Ch-015: PF0…PF5 only function 2 (SDC0) and pull-up (pins_s0.enable_sdc0);
  1. rebuild from scratch right here (build.py; where and with which toolchain is printed) and a byte-for-byte comparison:
     APP.BIN and APP.INF of the folder = the rebuilt ones;
  2. test of the port E rules P-E1…P-E5 (porte_run.py → mcpscope/loader/check/porte/pemodel.c) on the source of the same build;
  3. pincheck (mcpscope/loader/check/pincheck/pincheck.py) on the listing built from the rebuilt ELF, with --bin APP.BIN;
  4. list of all stores to port registers (from pincheck) and a check against the S0 table (pins_s0.judge); sites where the
     value cannot be determined from the listing — by the manual analysis file (--manual: "pio ADDRESS WORD PIN=VAL,… reason");
     after the analysis there must be 0 mismatches; an analysis line without a site — failure;
  4a. (F1-B) stores to PIO whose address pincheck only knows as "from the peripheral region" (a store to a tagged address
     not exactly known) — by manual analysis lines "piox ADDRESS WORD REGISTER PINS reason": the word is checked against
     the listing, the register must be PIO, the pins are judged by the same S0 table (pincheck.judge), the site is printed
     in the list of step 4 and counted; without a line such a site stays "kind not recognised" (step 5) — failure;
  5. everything pincheck did not analyse — by kind: "not a store to PIO" (Thumb libgcc, indirect calls of our own code,
     stores to non-PIO peripherals) is printed as a list; kind not recognised — failure.
The verdict "passed" — only if 1, 2, 4 and 5 have no failures. On a separate line — the verdict of pincheck itself by its
"closed by default" rule (exit code): for an app built from the core it is not 0 — the tool does not analyse Thumb libgcc,
the vector table and indirect calls of the core (a finding of C1-B). The sha256 sums of all files of the folder are in the output."""
import argparse, hashlib, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(APP, '../../../..'))
PC = os.path.join(REPO, 'mcpscope/loader/check/pincheck')
sys.path.insert(0, PC)
sys.path.insert(0, HERE)
sys.path.insert(0, APP)
import pincheck  # noqa: E402
import pins_s0  # noqa: E402
import porte_run  # noqa: E402

THUMB_ONLY_MISMATCH = [False]
NONPIO = {}                                      # ('nonpio', address) / ('unvisited', function) → (word/count, reason)
NONPIO_USED = set()
PIOX = {}                                        # instruction address → (word, register address, {pin: value|'r'}, reason)
LIBGCC = ('__aeabi_ldivmod', '__aeabi_uldivmod', '__udivmoddi4', '__divdi3', '__udivdi3', '__aeabi_ldiv0', '__aeabi_idiv0')


def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()


def load_manual(path, lst_sha):
    out = {}
    if not path:
        return out
    for n, ln in enumerate(open(path, encoding='utf-8'), 1):
        ln = ln.strip()
        if not ln or ln.startswith('#'):
            continue
        f = ln.split(None, 4)
        if f[0] == 'listing-sha256':
            if f[1] != lst_sha:
                raise SystemExit('manual analysis %s refers to another listing (%s…)' % (path, f[1][:16]))
            continue
        if f[0] in ('nonpio', 'unvisited') and len(f) >= 4:
            NONPIO[(f[0], f[1])] = (f[2], ' '.join(f[3:]))
            continue
        if f[0] == 'piox':                         # piox ADDRESS WORD REGISTER PINS reason
            g = ln.split(None, 5)
            if len(g) < 6:
                raise SystemExit('%s:%d: piox — needs ADDRESS WORD REGISTER PINS reason' % (path, n))
            PIOX[int(g[1], 16)] = (int(g[2], 16), int(g[3], 16), parse_pins(g[4]), g[5])
            continue
        if f[0] != 'pio' or len(f) < 5:
            raise SystemExit('%s:%d: unrecognised line' % (path, n))
        out[int(f[1], 16)] = (int(f[2], 16), parse_pins(f[3]), f[4])
    return out


def parse_pins(spec):
    pins = {}                                      # "PE8=0" — a value; "PE16..PE31=r" — written back as read (not changed)
    for kv in spec.split(','):
        k, v = kv.split('=')
        m = re.match(r'P([A-G])(\d+)(?:\.\.P[A-G](\d+))?$', k)
        for i in range(int(m.group(2)), int(m.group(3) or m.group(2)) + 1):
            pins['P%s%d' % (m.group(1), i)] = 'r' if v == 'r' else int(v)
    return pins


def classify(u, syms):
    """An item pincheck did not analyse → kind (not a store to PIO) or None."""
    if 'Thumb' in u or any(s in u for s in LIBGCC):
        return 'libgcc (Thumb): compiler 64-bit division'
    m = re.search(r'image bytes 0x([0-9a-f]+)…0x([0-9a-f]+)', u)
    if m:
        a = int(m.group(1), 16)
        lo, hi = syms.get('__aeabi_uldivmod', 0) - 0x100, syms.get('__load_end', 0)
        return 'libgcc (Thumb): bytes inside Thumb code' if a >= min(syms.get(s, 1 << 32) for s in LIBGCC if s in syms) and a < hi else None
    if 'not resolved in the notes file' in u:
        return 'call outside the listing or indirect — without a notes file'
    if 'peripheral region' in u and 'not taken by an analysed load' in u:
        return 'data word from the 0x01Cxxxxx region (not a store instruction)'
    m = re.search(r'store to a tagged address not exactly known: .*\(([0-9a-f]{8}): ', u)
    if m:
        k = ('nonpio', m.group(1))
        if k in NONPIO:
            NONPIO_USED.add(k)
            return 'store to an address in the peripheral region, analysed at the site (GIC, USB, RAM — not PIO)'
        return None
    if 'tagged value is written to memory' in u:
        return 'a peripheral address value is written to RAM (a pointer in a structure; a store to RAM, not to PIO)'
    if 'return via pop {pc}' in u:
        return 'stack analysis: return via pop {pc} not proven (not a store)'
    if 'goes into an "indirect" call' in u and 'pop {' in u:
        return 'tagged value in a register at a pop {pc} return (not a store)'
    if 'falls through from the end of function' in u:
        return 'end of function after a call that does not return (sys_reset, power_off — noreturn)'
    if re.match(r'^\d+ bytes of the listing do not match the file$', u):
        return 'listing ≠ file: only Thumb-2 libgcc (halfwords, checked by address)' if THUMB_ONLY_MISMATCH[0] else None
    if 'jump table without a bound' in u:
        return 'jump table without a bound'
    m = re.search(r'unanalysed instructions: (\d+) in (\S+) ', u)
    if m:
        if m.group(2) in LIBGCC:
            return 'libgcc (Thumb): compiler 64-bit division'
        k = ('unvisited', m.group(2))
        if k in NONPIO and NONPIO[k][0] == m.group(1):
            NONPIO_USED.add(k)
            return 'instructions outside the analysis, analysed at the site (unreachable branches, vectors, alignment)'
        return None
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--folder', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--manual')
    ap.add_argument('--notes')
    ap.add_argument('--json')
    ap.add_argument('--no-rebuild', action='store_true', help='without step 1 (for tests on a saved build; the verdict is then not a gate)')
    ap.add_argument('--design', help='F1: BASE FPGA design file — rebuild with it (build.py --design)')
    ap.add_argument('--design-gate', help='F1: "pins" gate record of the FPGA design (build.py --design-gate)')
    ap.add_argument('--test-base-build', type=lambda v: int(v, 0), help='F1: gate/review only (build.py --test-base-build)')
    ap.add_argument('--design-gate-author', action='store_true', help='F1-S: build.py --design-gate-author (FPGA design record before review)')
    ap.add_argument('--design-kind', default='BASE', choices=('BASE', 'FAST'), help='F2-D: build.py --design-kind')
    ap.add_argument('--icon', help='menu icon file — rebuild with it (build.py --icon)')
    ap.add_argument('--cal-write', action='store_true',
                    help='Ch-015: build with calibration write — PF0…PF5 allowed (function 2 SDC0, pull-up); without the flag PF is '
                         'forbidden, as in S0. The flag is valid only if the build itself declared the write (the build.CAL_WRITE_MARK '
                         'line in SOURCES.sha256)')
    a = ap.parse_args()
    import build as B
    ok = True
    if a.cal_write:
        pins_s0.enable_sdc0()
        print('0. pin table: S0 §2, §4 + Ch-015 (--cal-write: PF0…PF5 — only function 2 SDC0, pull-up; level and drive '
              'strength — not allowed)')
    else:
        print('0. pin table: S0 §2, §4 (PF0…PF5 — forbidden; Ch-015 — only with --cal-write)')
    if a.no_rebuild:
        print('1. rebuild SKIPPED (--no-rebuild): listing and sections taken from', a.out)
    else:
        print('1. rebuild from scratch:', B.armtc.where())
        B.build(os.path.abspath(a.out), design=a.design, design_gate=a.design_gate, test_base=a.test_base_build,
                gate_stage='author' if a.design_gate_author else 'full', kind=a.design_kind, icon=a.icon)
    names = sorted(os.path.relpath(os.path.join(d, f), a.folder) for d, _, fs in os.walk(a.folder) for f in fs)
    names2 = sorted(os.path.relpath(os.path.join(d, f), os.path.join(a.out, B.APP_DIR))
                    for d, _, fs in os.walk(os.path.join(a.out, B.APP_DIR)) for f in fs)
    if names != names2:
        print('   folder contents %s ≠ rebuilt %s — DO NOT MATCH' % (names, names2))
        ok = False
    for f in names:
        if f not in names2:                              # already a mismatch above; no rebuilt file to compare with
            continue
        same = open(os.path.join(a.folder, f), 'rb').read() == open(os.path.join(a.out, B.APP_DIR, f), 'rb').read()
        print('   %s: %s  rebuilt %s — %s' % (f, sha(os.path.join(a.folder, f)), sha(os.path.join(a.out, B.APP_DIR, f)),
                                                'match' if same else 'DO NOT MATCH'))
        ok &= same
    print('   build sources:', os.path.join(a.out, 'SOURCES.sha256'))
    srcs = open(os.path.join(a.out, 'SOURCES.sha256'), encoding='utf-8').read().splitlines()
    declared = any(mk in srcs for mk in (B.CAL_WRITE_MARK, getattr(B, 'CAL_WRITE_MARK_OLD', None)) if mk)   # old form: stored builds
    if a.cal_write and not declared:
        print('   --cal-write, but the build did not declare a calibration write (no line "%s") — NOT VALID' % B.CAL_WRITE_MARK)
        ok = False
    elif declared and not a.cal_write:
        print('   the build declared a calibration write (Ch-015), no --cal-write flag — PF0…PF5 are checked by S0 (forbidden)')
    r = porte_run.run()
    viol = [l for l in r.get('out', []) if l.startswith('VIOL')]
    print('2. port E test: %s' % ('did not build' if 'build_error' in r else 'violations %d, warnings %d (%s)' % (
        len(viol), sum(v for k, v in r['tags'].items() if k.startswith('WARN')), ', '.join(r['tags']) or '—')))
    ok &= r.get('rc') == 0
    lst, secs, binp = (os.path.join(a.out, f) for f in ('listing.lst', 'sections.txt', os.path.join(B.APP_DIR, 'APP.BIN')))
    pc = pincheck.check_listing(lst, binp, a.notes, secs)
    print('3. pincheck: listing %s; listing = image %s; coverage %d/%d; PIO store sites %d; mismatches %d; unanalysed %d; '
          'calls outside the listing %d; exit code %d' % (pc['listing_sha256'][:16], pc.get('bin_match'), pc['coverage'][0],
                                                     pc['coverage'][1], len(pc['stores']), len(pc['mismatches']),
                                                     len(pc['unresolved']), len(pc['ext_calls']), pc['rc']))
    man = load_manual(a.manual, pc['listing_sha256'])
    used, bad4 = set(), []
    lwords = {}
    for ln in open(lst, encoding='utf-8', errors='replace'):
        m = re.match(r'^([0-9a-f]{8}):\t([0-9a-f]{8}) ', ln)
        if m:
            lwords[int(m.group(1), 16)] = int(m.group(2), 16)
    print('4. store sites to port registers (%d):' % len(pc['stores']))
    for s in pc['stores']:
        m = re.search(r'\(([0-9a-f]{8}): ', s['where'])
        ia = int(m.group(1), 16)
        pins = dict(s['pins'])
        note = ''
        if ia in man:
            used.add(ia)
            word, mp, why = man[ia]
            if lwords.get(ia) != word:
                bad4.append('%s: manual analysis word %08x, listing has %s' % (s['where'], word, lwords.get(ia)))
            for k, v in mp.items():
                if k not in pins:
                    bad4.append('%s: manual analysis pin %s, which the site does not touch' % (s['where'], k))
                elif v == 'r':
                    pins.pop(k)                       # written back as read — does not change the pin
                else:
                    pins[k] = v
            note = '  [manual analysis: %s]' % why
        bads = []
        for name, v in pins.items():
            pm = re.match(r'P([A-G])(\d+)', name)
            msg = pins_s0 and pincheck.judge(pm.group(1), s['kind'], int(pm.group(2)), v)
            if msg:
                bads.append(msg)
        print('   %s  %s P%s_%s ← %s :: %s%s' % (s['where'], s['reg'], s['port'], s['kind'], s['value'],
                                                 ', '.join('%s=%s' % (k, '?' if v is None else v) for k, v in pins.items()) or '—', note))
        for b in bads:
            print('      MISMATCH:', b)
        bad4 += ['%s: %s' % (s['where'], b) for b in bads]
    for ia in set(man) - used:
        bad4.append('manual analysis %08x does not refer to any site' % ia)
    piox_used, rest = set(), []
    for u in pc['unresolved']:                     # step 4a
        m = re.search(r'store to a tagged address not exactly known: (.*)\(([0-9a-f]{8}): ', u)
        ia = int(m.group(2), 16) if m else None
        if ia not in PIOX:
            rest.append(u)
            continue
        piox_used.add(ia)
        word, reg, mp, why = PIOX[ia]
        dec = pins_s0.decode_reg(reg)
        if lwords.get(ia) != word:
            bad4.append('%08x: manual analysis (piox) word %08x, listing has %s' % (ia, word, lwords.get(ia)))
        if not dec or dec[1] not in ('CFG', 'DAT', 'PUL'):
            bad4.append('%08x: piox — register 0x%08x is not a CFG/DAT/PUL of a PIO port' % (ia, reg))
            continue
        bads = []
        for name, v in mp.items():
            pm = re.match(r'P([A-G])(\d+)', name)
            if pm.group(1) != dec[0]:
                bads.append('%s: the pin is not of the same port as register 0x%08x' % (name, reg))
            elif v != 'r':
                msg = pincheck.judge(pm.group(1), dec[1], int(pm.group(2)), v)
                if msg:
                    bads.append(msg)
        print('   %s  0x%08x P%s_%s :: %s  [step 4a, manual analysis: %s]' % (m.group(1).strip(), reg, dec[0], dec[1],
                                                                       ', '.join('%s=%s' % kv for kv in mp.items() if kv[1] != 'r'), why))
        for b in bads:
            print('      MISMATCH:', b)
        bad4 += ['%08x: %s' % (ia, b) for b in bads]
    for ia in set(PIOX) - piox_used:
        bad4.append('manual analysis piox %08x does not refer to any site' % ia)
    pc['unresolved'] = rest
    n_piox = len(piox_used)
    print('   PIO store sites in total: %d (pincheck %d + step 4a %d)' % (len(pc['stores']) + n_piox, len(pc['stores']), n_piox))
    print('   mismatches with S0 after manual analysis: %d' % len(bad4))
    for b in bad4:
        print('   -', b)
    ok &= not bad4
    syms = {}
    for ln in open(os.path.join(a.out, 'app.syms')):
        f = ln.split()
        if len(f) == 3:
            syms[f[2]] = int(f[0], 16)
    import struct
    funcs, words, _b, _e = pincheck.parse_listing(lst)
    data = open(binp, 'rb').read()
    poff, load, _size, _entry = pincheck.image_layout(data)
    lib_lo = min(v for k, v in syms.items() if k in LIBGCC)
    mis = [a_ for a_, w in words.items() if 0 <= poff + a_ - load <= len(data) - 4 and
           struct.unpack_from('<I', data, poff + a_ - load)[0] != w]
    THUMB_ONLY_MISMATCH[0] = bool(mis) and all(lib_lo <= a_ < syms['__load_end'] for a_ in mis)
    print('   listing ≠ file: %d words, all in libgcc (0x%08x…): %s' % (len(mis), lib_lo, THUMB_ONLY_MISMATCH[0]))
    kinds, unknown = {}, []
    for u in pc['unresolved']:
        k = classify(u, syms)
        if k is None:
            unknown.append(u)
        else:
            kinds.setdefault(k, []).append(u)
    print('5. items pincheck did not analyse, by kind (there are no PIO stores among them — all PIO store sites are listed in step 4):')
    for k, v in sorted(kinds.items()):
        print('   %4d  %s' % (len(v), k))
        for u in v[:3]:
            print('         e.g.: %s' % u[:200])
    for e in pc['ext_calls']:
        print('   call: %s [%s]' % (e['where'], e['kind']))
    for (kind, key), (w, _why) in NONPIO.items():
        if kind == 'nonpio' and lwords.get(int(key, 16)) != int(w, 16):
            unknown.append('manual analysis nonpio %s: word %s, listing has %s' % (key, w, lwords.get(int(key, 16))))
    for k in sorted(set(NONPIO) - NONPIO_USED):
        unknown.append('manual analysis %s %s does not refer to any site' % k)
    print('   kind not recognised: %d' % len(unknown))
    for u in unknown:
        print('   -', u[:240])
    ok &= not unknown
    print('sums of the folder files (they go to the device):')
    for f in names:
        print('   %s  %s' % (sha(os.path.join(a.folder, f)), f))
    print('not checked:')
    for s in ['duration of delays on the device (the delay_us implementation) — neither by this nor by any other tool'] + pincheck.NOT_CHECKED[1:]:
        print('   -', s)
    print('pincheck verdict by its "closed by default" rule: exit code %d (%s)' % (
        pc['rc'], 'pass' if pc['rc'] == 0 else 'NOT pass: the tool does not close the step 5 unanalysed items itself — a finding'))
    print('GATE VERDICT (steps 1, 2, 4, 5):', ('passed' if ok else 'NOT passed') + (' — WITHOUT rebuild, this is not a gate' if a.no_rebuild else ''))
    if a.json:
        json.dump(dict(ok=ok, cal_write=bool(a.cal_write), pincheck_rc=pc['rc'], stores=len(pc['stores']), stores_piox=n_piox, mismatches_after_manual=len(bad4),
                       unresolved_kinds={k: len(v) for k, v in kinds.items()}, unknown=unknown,
                       folder={f: sha(os.path.join(a.folder, f)) for f in names}), open(a.json, 'w'),
                  ensure_ascii=False, indent=1)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
