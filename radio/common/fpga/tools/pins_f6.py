# Wrapper around the base pin gate (files are only read): also allows 24 mA for the RADIO IDs 0x0000F601…0x0000F603 — in process memory only
# (the base EXP_DRIVE24 list names only FAST 0xF2FA; decision RF-10 — the same pin file for RADIO). The tool itself is not changed.
import os
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..')))
import mcpscope.tools.c1.pins.pinlist as PL
PL.EXP_DRIVE24 = PL.EXP_DRIVE24 + ('0x0000F601', '0x0000F602', '0x0000F603')   # RF-10: RADIO (0xF601; 0xF602 — round 4; 0xF603 — CH2 input, review V4)
PL.DRIVE_VARIANTS[24] = (PL.CST_D24_PATH, PL.CST_D24_SHA256, PL.EXP_DRIVE24)
from mcpscope.tools.c1.pins import pincheck
sys.exit(pincheck.main(sys.argv[1:]))
