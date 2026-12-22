"""RADIO, R4: frames *.rgb565 (1022×600) from host/host.c → *.png (PC only)."""
import glob, os, sys
import numpy as np
from PIL import Image
for p in sorted(glob.glob(os.path.join(sys.argv[1], '*.rgb565'))):
    a = np.fromfile(p, '<u2').reshape(600, 1022).astype(np.uint16)
    r, g, b = a >> 11, (a >> 5) & 63, a & 31
    Image.fromarray(np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)).save(p[:-7] + '.png')
    os.remove(p)
    print('PNG', p[:-7] + '.png')
