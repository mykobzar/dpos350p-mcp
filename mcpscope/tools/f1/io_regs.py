# F1.1-S (No. 212): initial values of flip-flops in the I/O blocks (IOLOGIC) from a Gowin bitstream file (s.fs).
# For each flip-flop with a location IOT/IOB/IOL/IOR<n>[A|B] (regs.json from reg_locs.py) — from the IOLOGIC fuse bit table of the
# GW1N-9C device (apicula): the mode (OUTMODE=OREG — output, CLKIMUX — input), bit OREG_REGSET=SET / IREG_REGSET=SET (in IOLOGIC
# only SET has a fuse bit; without it — RESET: so in the apicula table, unlike CLS, where RESET has the bit), bit
# GSR=DISGSR (global set/reset disabled — then the initial value after load is not defined). Check: "after load" =
# netlist INIT, global set/reset not disabled. Run with: ~/opt/fpga/oss-cad-suite/bin/tabbypy3 (apicula oss-cad-suite).
#   io_regs.py s.fs regs.json   → code 0: for all IOLOGIC flip-flops the value after load = INIT, the mode is recognized, GSR is not disabled.
# Tables — apicula 0.36.dev13+g79c52d7ad (oss-cad-suite in ~/opt/fpga, MIT), device GW1N-9C; tables are only read.
import sys, json, re, importlib.resources, warnings, collections
warnings.filterwarnings('ignore')
from apycula import chipdb, attrids
from apycula.chipdb import load_chipdb
from apycula.bslib import read_bitstream
from apycula.gowin_unpack import parse_attrvals
with importlib.resources.path('apycula', 'GW1N-9C.msgpack.xz') as p: db = load_chipdb(p)
bitmap, *_ = read_bitstream(sys.argv[1])
bm = chipdb.tile_bitmap(db, bitmap)
dffs = json.load(open(sys.argv[2]))
li = db.rev_logicinfo('IOLOGIC')
n2v = attrids.iologic_num2val
fwd = {v: k for k, v in li.items()}
A, V = attrids.iologic_attrids, attrids.iologic_attrvals


def tile_of(side, n):
    return {'IOT': (0, n - 1), 'IOB': (db.rows - 1, n - 1), 'IOL': (n - 1, 0), 'IOR': (n - 1, db.cols - 1)}[side]


def has_fuse(ttyp, tab, a, v):
    """Whether the table has a fuse bit for a=v (otherwise the value is the default, without a bit)."""
    c = fwd.get((A[a], V[v]))
    return c is not None and any(c in key for key in db.shortval[ttyp].get(tab, {}))


rows, stat, bad = [], collections.Counter(), 0
# First — the table itself: SET has a bit, RESET does not (on all cell types where our flip-flops are)
for inst, (typ, locs, init) in sorted(dffs.items()):
    for l in locs:
        m = re.fullmatch(r'(IO[TBLR])(\d+)\[([AB])\]', l)
        if not m:
            continue
        r, c = tile_of(m[1], int(m[2]))
        t, ttyp = bm[(r, c)], db[r, c].ttyp
        tab = 'IOLOGIC' + m[3]
        av = {a: n2v.get(v, v) for a, v in parse_attrvals(t, li, db.shortval[ttyp][tab], A, 'IOLOGIC').items()}
        out = av.get('OUTMODE') == 'OREG'
        inp = 'CLKIMUX' in av
        tbl = (has_fuse(ttyp, tab, 'OREG_REGSET', 'SET'), has_fuse(ttyp, tab, 'OREG_REGSET', 'RESET'),
               has_fuse(ttyp, tab, 'IREG_REGSET', 'SET'), has_fuse(ttyp, tab, 'IREG_REGSET', 'RESET'))
        if out == inp:
            kind, after = 'NOT RECOGNIZED', None
        elif out:
            kind, after = 'output (OREG)', 1 if av.get('OREG_REGSET') == 'SET' else 0
        else:
            kind, after = 'input (IREG)', 1 if av.get('IREG_REGSET') == 'SET' else 0
        gsr_off = av.get('GSR') == 'DISGSR'
        ok = after == init and not gsr_off and tbl == (True, False, True, False)
        bad += not ok
        stat[kind, 'match' if ok else 'MISMATCH'] += 1
        rows.append(f'{l:10} R{r+1}C{c+1} type {ttyp:3} {kind:16} {typ:5} INIT={init} after load {after} '
                    f'GSR {"OFF" if gsr_off else "on"} {"" if ok else "≠ "}{inst}  {sorted(av.items())}')
print('\n'.join(rows))
for k, v in sorted(stat.items()):
    print(k, v)
# Completeness: all IOLOGIC of the bitstream file with an enabled register (OUTMODE=OREG, CLKIMUX or the SET bit) — against the locations from regs.json
places = set()
for inst, (typ, locs, init) in dffs.items():
    for l in locs:
        m = re.fullmatch(r'(IO[TBLR])(\d+)\[([AB])\]', l)
        if m:
            places.add((tile_of(m[1], int(m[2])), m[3]))
used = {}
for (r, c), t in bm.items():
    ttyp = db[r, c].ttyp
    for ab in 'AB':
        tab = 'IOLOGIC' + ab
        if tab not in db.shortval.get(ttyp, {}):
            continue
        av = {a: n2v.get(v, v) for a, v in parse_attrvals(t, li, db.shortval[ttyp][tab], A, 'IOLOGIC').items()}
        if av.get('OUTMODE') or av.get('INMODE') or 'CLKIMUX' in av or 'CLKOMUX' in av or \
                av.get('OREG_REGSET') == 'SET' or av.get('IREG_REGSET') == 'SET':
            used[((r, c), ab)] = av
# I/O registers not of the DFF kind (IDDR/IDES — INMODE, ODDR/OSER — OUTMODE not OREG) are not in regs.json (they are not DFF*
# of the netlist); listed by mode, their initial value — on a separate line (SET bit / GSR)
extra = {k: v for k, v in sorted(used.items()) if k not in places}
modes = collections.Counter()
for (rc, ab), av in extra.items():
    mode = 'IN ' + str(av.get('INMODE', '—')) + ' / OUT ' + str(av.get('OUTMODE', '—'))
    modes[mode, 'SET' if 'SET' in (av.get('OREG_REGSET'), av.get('IREG_REGSET')) else 'no SET',
          'GSR OFF' if av.get('GSR') == 'DISGSR' else 'GSR on'] += 1
    if av.get('OUTMODE') == 'OREG' or ('CLKIMUX' in av and not av.get('INMODE')):
        bad += 1                                         # a DFF-kind register without a flip-flop in the netlist — must not happen
        print('  REGISTER WITHOUT A FLIP-FLOP IN THE NETLIST:', f'R{rc[0]+1}C{rc[1]+1}[{ab}]', sorted(av.items()))
print(f'IOLOGIC with an enabled register in the bitstream file: {len(used)}; DFF* flip-flops from the netlist: {len(used) - len(extra)}; '
      f'other (not DFF*): {len(extra)}')
for k, v in sorted(modes.items()):
    print('  ', k, v)
print(f'IOLOGIC flip-flops: {sum(stat.values())}; mismatches: {bad}')
sys.exit(0 if bad == 0 and sum(stat.values()) > 0 else 1)
