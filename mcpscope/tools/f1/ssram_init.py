# F1.1: contents of LUT0..LUT3 (16 bits) in a CFU in SSRAM mode, from the apicula LUT table (bit = 0 if the fuse bit is set). tabbypy3 ssram_init.py s.fs R..C.. …
import sys, importlib.resources, warnings
warnings.filterwarnings('ignore')
from apycula import chipdb
from apycula.chipdb import load_chipdb
from apycula.bslib import read_bitstream
with importlib.resources.path('apycula', 'GW1N-9C.msgpack.xz') as p: db = load_chipdb(p)
bitmap, *_ = read_bitstream(sys.argv[1])
bm = chipdb.tile_bitmap(db, bitmap)
for name in sys.argv[2:]:
    r, c = map(int, name[1:].split('C'))
    t = bm[(r-1, c-1)]
    vals = []
    for i in range(4):
        lm = db[r-1, c-1].bels[f'LUT{i}'].flags
        v = 0
        for bit, fl in lm.items():
            if not all(t[y][x] for y, x in fl): v |= 1 << bit
        vals.append(f'{v:04X}')
    print(name, 'LUT0..3 =', ' '.join(vals))
