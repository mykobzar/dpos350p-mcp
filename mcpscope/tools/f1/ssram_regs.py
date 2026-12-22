# F1.1 (No. 207): from a Gowin bitstream file (s.fs) — all CFUs in SSRAM mode (bit MODE=SSRAM in CLS3) and, for each flip-flop
# with a location R..C..[cls][A|B] (reg_locs.py), the REGx_REGSET=RESET bit against the netlist INIT. Run with: ~/opt/fpga/oss-cad-suite/bin/tabbypy3 (apicula oss-cad-suite).
#   ssram_regs.py s.fs regs.json   → code 0: the bit matches INIT for all flip-flops and there are no flip-flops in SSRAM blocks; 1 — otherwise.
# Fuse bit tables — apicula 0.36.dev13+g79c52d7ad (oss-cad-suite in ~/opt/fpga), device GW1N-9C.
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
li = db.rev_logicinfo('SLICE'); fwd = {v: k for k, v in li.items()}
rv = {v: k for k, v in attrids.cls_attrvals.items()}
def fuse(ttyp, cls, a, v):
    c = fwd[(attrids.cls_attrids[a], attrids.cls_attrvals[v])]
    for key, bits in db.shortval[ttyp].get(cls, {}).items():
        if set(k for k in key if k) == {c}: return sorted(bits)
ss = set()
for (row, col), t in bm.items():
    sv = db.shortval.get(db[row, col].ttyp, {})
    if 'CLS3' in sv and rv.get(parse_attrvals(t, li, sv['CLS3'], attrids.cls_attrids, 'CLS').get('MODE')) == 'SSRAM':
        ss.add(f'R{row+1}C{col+1}')
print('CFUs in SSRAM mode (%d):' % len(ss), ' '.join(sorted(ss, key=lambda s: tuple(map(int, s[1:].split('C'))))))
stat = collections.Counter(); rows = []
for inst, (typ, locs, init) in sorted(dffs.items()):
    for l in locs:
        m = re.fullmatch(r'R(\d+)C(\d+)\[(\d)\]\[([AB])\]', l)
        if not m: stat['IO', typ] += 1; continue
        r, c, cls, ab = int(m[1]), int(m[2]), int(m[3]), m[4]
        t = bm[(r-1, c-1)]; ttyp = db[r-1, c-1].ttyp
        b = fuse(ttyp, f'CLS{cls}', f'REG{0 if ab == "A" else 1}_REGSET', 'RESET')
        reset = all(t[y][x] for y, x in b)
        tile = f'R{r}C{c}'
        ok = (init == 0) == reset
        stat[('SSRAM' if tile in ss else 'regular'), 'match' if ok else 'MISMATCH'] += 1
        if tile in ss or not ok:
            rows.append(f'{tile}[{cls}][{ab}] {typ} INIT={init} RESET bit={"set" if reset else "not set"} → after load {0 if reset else 1} {"" if ok else "≠ INIT"} {inst}')
for k, v in sorted(stat.items()): print(k, v)
print('\n'.join(rows))
n_ss_regs = stat['SSRAM', 'match'] + stat['SSRAM', 'MISMATCH']
bad = sum(v for k, v in stat.items() if k[1] == 'MISMATCH')
print(f'flip-flops in SSRAM blocks: {n_ss_regs}; RESET bit mismatches with INIT: {bad}')
sys.exit(0 if n_ss_regs == 0 and bad == 0 else 1)
