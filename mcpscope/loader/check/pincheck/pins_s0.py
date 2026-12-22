"""Processor pin table for checking a build of the processor program (L1-B).

Sources (nothing from memory):
  * PIO registers — R11 datasheet, `dpos350p/dl/esp_e0/r11/r11_ds.txt:11465-11494` (base 0x01C20800; Pn_CFG0…3 = n*0x24+0x00…0x0C,
    Pn_DAT +0x10, Pn_DRV0/1 +0x14/+0x18, Pn_PUL0/1 +0x1C/+0x20, n = 1…6 = B…G; interrupts 0x200+n*0x20, n = 1, 2 — PB, PG);
    CFG fields — 4 bits per pin (000 input, 001 output, 111 disabled), PUL/DRV — 2 bits; PC functions: 011 = SPI0
    (r11_ds.txt:11688-11714);
  * which pins exist — pin table DS-R11:2494-2592 (PB0…PB10, PC0…PC3, PD0…PD21, PE0…PE3, PE6…PE15, PE20…PE22, PE24,
    PF0…PF5, PG6…PG13);
  * what is allowed — the pin spec: processor table, the 19 "input only, do not touch" pins (N-4…N-6) and the port E rules.
The "allowed" set is for the "loader / subproject app" profile.
"""

PIO = 0x01C20800
PORTS = {1: "B", 2: "C", 3: "D", 4: "E", 5: "F", 6: "G"}
EXISTS = {
    "B": set(range(0, 11)), "C": set(range(0, 4)), "D": set(range(0, 22)),
    "E": set(range(0, 4)) | set(range(6, 16)) | {20, 21, 22, 24}, "F": set(range(0, 6)), "G": set(range(6, 14)),
}
ANY = None  # any value

# (port, pin) → {"cfg": allowed functions | ANY, "dat": bool, "pul": allowed pulls | ANY | set(), "why": source}
# No key — the pin must not be touched at all.
ALLOWED = {}
for p in (0, 2, 3):
    ALLOWED[("E", p)] = {"cfg": {0, 1, 2}, "dat": True, "pul": {0, 1, 2},
                         "why": "pin spec: PE0/PE2/PE3 — output only with PE1 = 0, otherwise input (CSI); order — port E test (P-E1…P-E5)"}
ALLOWED[("E", 1)] = {"cfg": {1}, "dat": True, "pul": {0, 1, 2}, "why": "pin spec: PE1 — output"}
for p in range(8, 16):
    ALLOWED[("E", p)] = {"cfg": {0, 1, 2}, "dat": True, "pul": {0, 1, 2},
                         "why": "pin spec: D0…D7 — output only while writing, otherwise input; order — port E test"}
for p in (20, 21):
    ALLOWED[("E", p)] = {"cfg": {0, 1}, "dat": True, "pul": set(),
                         "why": "pin spec: PE20/PE21 — exchange with the MS5351M as in the stock firmware (output; SDA is an input during the reply)"}
ALLOWED[("C", 0)] = {"cfg": {0, 3}, "dat": True, "pul": set(), "why": "pin spec: PC0 — MISO, input only (0 input, 3 SPI0_MISO)"}
for p in (1, 2, 3):
    ALLOWED[("C", p)] = {"cfg": {1, 3}, "dat": True, "pul": set(), "why": "pin spec: PC1 CLK, PC2 CS, PC3 MOSI — output (1 or 3 SPI0)"}
for p in (6, 7):
    ALLOWED[("G", p)] = {"cfg": {0, 1}, "dat": True, "pul": set(),
                         "why": "pin spec: PG6/PG7 — touch SDA/SCL as in the stock firmware (output; SDA is an input during the reply)"}

WHY_FORBIDDEN = {
    ("E", 22): "pin spec: PE22 must not be touched at all (touch, layout ❓ N-18)",
    ("E", 24): "pin spec: PE24 must not be touched at all (touch, layout ❓ N-18)",
    ("E", 6): "pin spec N-4: input only, do not touch", ("E", 7): "pin spec N-4: input only, do not touch",
}
for p in range(0, 11):
    WHY_FORBIDDEN[("B", p)] = "pin spec N-5: input only, do not touch"
for p in range(8, 14):
    WHY_FORBIDDEN[("G", p)] = "pin spec N-6: input only, do not touch"
for p in range(0, 22):
    WHY_FORBIDDEN[("D", p)] = "pin spec: the screen port is set up by the stock firmware; subproject programs do not change it (N-11)"
for p in range(0, 6):
    WHY_FORBIDDEN[("F", p)] = "pin spec: PF — the disk; the subproject app does not touch these pins"

# Ch-015 (F1.4-Z, 2026-12-03): the app that writes the calibration file
# (tools/c1/app/core/sdmmc.c) puts PF0…PF5 into function 2 — SDC0 (DS-V3s 11832-11880: PF0 D1, PF1 D0, PF2 CLK, PF3 CMD, PF4 D3,
# PF5 D2) with pull-up (DS-V3s 11952: 01), as the stock firmware does (dpos_named.c FUN_400675b0 → FUN_400631d4(…, 2, 1)).
# Level (DAT) and drive strength (DRV) — do not touch; functions 0 (input), 1 (output), 3 (JTAG/UART) and 7 — not allowed. Only
# for the app gate (gate_c1.py calls enable_sdc0() only with --cal-write for a build that declared a calibration write); the
# loader gate (gate.py) uses the pin spec table without this entry.
SDC0_PF = {("F", p): {"cfg": {2}, "dat": False, "pul": {1},
                      "why": "Ch-015: PF0…PF5 — only function 2 (SDC0) and pull-up, as the stock firmware does"} for p in range(6)}


def enable_sdc0():
    """Ch-015: allow PF0…PF5 = SDC0 (for the app gate with a calibration write)."""
    ALLOWED.update(SDC0_PF)


FORBIDDEN_19 = sorted([("E", 6), ("E", 7)] + [("B", p) for p in range(11)] + [("G", p) for p in range(8, 14)])
assert len(FORBIDDEN_19) == 19  # pin spec summary: 19 pins


def decode_reg(addr):
    """Address → (port, kind, register number) or None. Kind: CFG, DAT, DRV, PUL, INT."""
    off = addr - PIO
    if off < 0 or off >= 0x400:
        return None
    if off >= 0x200:
        n = (off - 0x200) // 0x20
        return ({1: "B", 2: "G"}.get(n, "?"), "INT", (off - 0x200) % 0x20)
    n, r = divmod(off, 0x24)
    if n not in PORTS:
        return ("?", "?", r)
    port = PORTS[n]
    if r < 0x10:
        return (port, "CFG", r // 4)
    if r == 0x10:
        return (port, "DAT", 0)
    if r < 0x1C:
        return (port, "DRV", (r - 0x14) // 4)
    return (port, "PUL", (r - 0x1C) // 4)


def fields(kind, idx):
    """→ list of (pin, low bit, width) of the fields in the register."""
    if kind == "CFG":
        return [(idx * 8 + k, k * 4, 3) for k in range(8)]
    if kind == "DAT":
        return [(k, k, 1) for k in range(32)]
    if kind in ("DRV", "PUL"):
        return [(idx * 16 + k, k * 2, 2) for k in range(16)]
    return []
