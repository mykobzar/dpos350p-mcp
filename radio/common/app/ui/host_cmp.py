#!/usr/bin/env python3
"""R4-b, PC check: frame from ui_host (RGB565, 1022×600, 2044-byte row) -> PNG and pixel-exact comparison with the mockup.
RGB565 -> RGB888 conversion — as in mock_ui.Screen.save(): (r<<3)|(r>>2), (g<<2)|(g>>4), (b<<3)|(b>>2).
Report: total differing pixels; per region of regions.csv for this screen (non-zero ones are printed); pixels outside the regions.
Run: python -I host_cmp.py frame.rgb565 mockup.png screen regions.csv out.png
"""
import csv, sys
import numpy as np
from PIL import Image

raw, mock, screen, regs, outp = sys.argv[1:6]
W, H = 1022, 600
a = np.fromfile(raw, '<u2').reshape(H, W).astype(np.uint16)
r, g, b = a >> 11, (a >> 5) & 63, a & 31
img = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)
Image.fromarray(img, 'RGB').save(outp)
ref = np.asarray(Image.open(mock).convert('RGB'))
diff = np.any(img != ref, -1)
inside = np.zeros((H, W), bool)
bad = []
n = 0
for row in csv.DictReader(open(regs)):
    if row['screen'] != screen:
        continue
    n += 1
    x, y, w, h = (int(row[k]) for k in 'xywh')
    inside[y:y + h, x:x + w] = True
    d = int(diff[y:y + h, x:x + w].sum())
    if d:
        bad.append((row['region'], d))
out_d = int((diff & ~inside).sum())
print('%s: differing pixels %d of %d; regions %d, with differences %d; outside regions %d -> %s'
      % (screen, int(diff.sum()), W * H, n, len(bad), out_d, outp))
for name, d in bad:
    print('   %-14s %d' % (name, d))
sys.exit(0 if not diff.sum() else 1)
