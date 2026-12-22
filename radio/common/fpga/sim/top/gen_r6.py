"""Vectors of the top-level testbench (base tb_f1.v) for the RADIO FPGA design: the base generator mcpscope/tools/f1/gen_f1.py is imported (read only),
only the build identity is replaced — ID 0xF601, BUILD_DATE of radio.v, RADIO table 0x0030…0x003F (R1 §1.1 + Ch-R1: 0x0035 = 0x4D).
Run: python -I gen_r6.py <dir> [--msps 950]"""
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../../../mcpscope/tools/f1')))
import gen_f1 as G  # noqa: E402

H = os.path.dirname(os.path.abspath(__file__))
top = open(os.path.join(H, '..', '..', 'radio.v'), encoding='utf-8').read()
V2 = os.environ.get('RADIO_V') == '2'      # variant 0xF602 (round 4): ID F602 (PWM from OSC; same table)
V3 = os.environ.get('RADIO_V') == '3'      # variant 0xF603 (review V4): F602 + CH2 input from the odd slots; same table
G.BUILD = 0xF603 if V3 else 0xF602 if V2 else int(re.search(r"\.USERCODE\(16'h([0-9A-F]{4})\)", top).group(1), 16)
G.MAXMHZ = int(re.search(r"\.MAXMHZ\(8'd(\d+)\)", top).group(1))   # RF-11: 95
G.DATE = int(re.search(r"\.BUILD_DATE\(32'h([0-9A-Fa-f]{8})\)", top).group(1), 16)


def caps(maxmhz=None):
    maxmhz = G.MAXMHZ if maxmhz is None else maxmhz
    b = [0x01, 0x06, 0x01, maxmhz, 0x3C, 0x4D, 1920 & 0xFF, 1920 >> 8, 0, 0, 0, 0, 0, 0, 0]
    x = 0
    for v in b:
        x ^= v
    return bytes(b + [x])


G.caps = caps
# values after loading the RADIO copy of s9_ana (R1 §2.3): 0x0309 (pin 41) = 0, 0x0314 = 2626, 0x0316 = 3990 — into the reference table
# (s1ref.RESET_VALUES is a dict in process memory; the base file is not changed)
G.S.RESET_VALUES.update({0x0309: 0, 0x0314: 2626 & 0xFF, 0x0315: 2626 >> 8, 0x0316: 3990 & 0xFF, 0x0317: 3990 >> 8})
G.main()
