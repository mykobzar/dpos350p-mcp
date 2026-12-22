#!/usr/bin/env python3
"""R4-b, PC check: mockup data that mock_ui.py took from the random number generator or drew as a picture.
Writes into folder OUT (argument):
  band.txt   — FM band on fm_main: 206 lines "height_in_pixels found(0/1)", exactly as in mock_ui.fm_main()
               (same rng with seed 7, fm_scan_levels() called first — as in mock_ui.main());
  sls.rgb565 — SlideShow picture 320×240 (RGB565, low byte first), cut out of common/ui/dab_main.png
               (this is the "decoded picture" the app hands to ui_image; the caption on it is part of the picture).
Run: python3 -I host_data.py OUT
"""
import os, sys
import numpy as np
from PIL import Image

UI = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../ui'))
sys.path.insert(0, UI)
import mock_ui as m                                   # noqa: E402  (the import only loads fonts and creates the rng)

out = sys.argv[1]
ch, lv = m.fm_scan_levels()                           # first rng call — as in mock_ui.main() -> fm_main()
h = 64
rows = []
for f, l in zip(ch, lv):
    bh = int(np.clip((l + 90) / 60 * (h - 4), 1, h - 4))
    found = any(abs(f - st[0]) < 0.05 for st in m.FM_ST)
    rows.append('%d %d' % (bh, 1 if found else 0))
open(os.path.join(out, 'band.txt'), 'w').write('\n'.join(rows) + '\n')

a = np.asarray(Image.open(os.path.join(UI, 'dab_main.png')).convert('RGB')).astype(np.uint16)
crop = a[76 + 8:76 + 8 + 240, 679 + 8:679 + 8 + 320]
px = ((crop[..., 0] >> 3) << 11) | ((crop[..., 1] >> 2) << 5) | (crop[..., 2] >> 3)
px.astype('<u2').tofile(os.path.join(out, 'sls.rgb565'))
print('host_data: band.txt (%d bars), sls.rgb565 (320x240)' % len(rows))
