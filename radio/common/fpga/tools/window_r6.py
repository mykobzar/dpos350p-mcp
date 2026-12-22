""""PE0 receive window" gate for RADIO (RF-11: fs ≤ 950 MS/s): the base tool mcpscope/tools/f1/window_f12.py —
read only; this wrapper only replaces the frequencies in process memory: gates at 850 and 950 (margin ≥ 16 steps, as the base has on MAIN),
998 MS/s — +5 % over 950 (like the base's 1050 over 1000: PCK inside the window). Arguments as for window_f12.py (s.sdf.gz from window_gate.sh)."""
import os
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../../mcpscope/tools/f1')))
import window_f12 as W  # noqa: E402
W.FREQS = (850, 950, 998)
W.MAIN = (850, 950)
sys.exit(W.main())
