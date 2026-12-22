#!/usr/bin/env python3
"""Build a patched DPOS350P update container (.iso) with the stage-0 plugin loader.

Usage: mkpatch.py STOCK.iso loader.bin OUT.iso

Refuses to run unless the stock image hash and every patched location match expectations.
Edits inside eGON.EXE:
  1. loader.bin is written into the 4 KB zero gap at 0x40093f00 (after the "DPOS350P" string);
  2. the main-loop call `bl ui_dispatch` at 0x4003477c is redirected to the loader;
  3. DATA_PATCHES: single bytes in the USB descriptors of the stock CDC mode (used only when the plugin enables CDC;
     stock firmware never does) — interface/IAD class → vendor 0xff, device class → 0x00, so that cdc_acm and
     ModemManager leave the device alone (docs 20 §4.4, 22 step 6a.4).
Then the 9-word checksum footer is recomputed.
"""
import hashlib
import struct
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
import fnirsi_iso  # noqa: E402

STOCK_SHA256 = "6635ddd661fa6aa6a36672c1428e74d0f78913a24fd5a425cebedff0acefd58c"
EXE_FILE_OFF = 0x51020          # eGON.EXE payload (after its 32-byte header) is loaded at BASE
BASE = 0x40000000
EXE_END = 0x400957E0

CAVE = 0x40093F00
CAVE_END = 0x40094EE0           # keep clear of the wave-name table at 0x40094ef0
HOOK_SITE = 0x4003477C          # main loop: bl ui_dispatch
UI_DISPATCH = 0x40052098

CDC_CFG_DESC = 0x4008C79C       # 75-byte configuration descriptor of the CDC mode (FUN_4006d7dc)
CDC_DEV_DESC = 0x40095414       # 18-byte device descriptor 8888:2222 (FUN_4006cfe4)
DATA_PATCHES = [                # (address, stock byte, new byte, what)
    (CDC_CFG_DESC + 13, 0x02, 0xFF, "IAD bFunctionClass CDC -> vendor"),
    (CDC_CFG_DESC + 22, 0x02, 0xFF, "interface 0 bInterfaceClass CDC comm -> vendor"),
    (CDC_CFG_DESC + 57, 0x0A, 0xFF, "interface 1 bInterfaceClass CDC data -> vendor"),
    (CDC_DEV_DESC + 4, 0x02, 0x00, "device bDeviceClass CDC -> per-interface"),
]


def off(va):
    assert BASE <= va < EXE_END, hex(va)
    return va - BASE + EXE_FILE_OFF


def bl(src, dst):
    rel = (dst - (src + 8)) >> 2
    assert -(1 << 23) <= rel < (1 << 23)
    return 0xEB000000 | (rel & 0xFFFFFF)


def main(stock_path, loader_path, out_path):
    stock = open(stock_path, "rb").read()
    d = bytearray(stock)
    if hashlib.sha256(d).hexdigest() != STOCK_SHA256:
        sys.exit("stock image hash mismatch — refusing to patch")
    if fnirsi_iso.compute(d) != fnirsi_iso.stored(d):
        sys.exit("stock checksum footer invalid")
    loader = open(loader_path, "rb").read()
    if CAVE + len(loader) > CAVE_END:
        sys.exit(f"loader too big: {len(loader)} bytes")
    if struct.unpack_from("<I", loader, 0)[0] & 0xFFFF0000 != 0xE92D0000:
        sys.exit("loader must start with loader_hook (push {...})")

    o = off(CAVE)
    if any(d[off(CAVE - 0x10) + 9: off(CAVE_END)]):   # after "DPOS350P\0" up to the table
        sys.exit("cave is not all zeros")
    d[o:o + len(loader)] = loader

    h = off(HOOK_SITE)
    if struct.unpack_from("<I", d, h)[0] != bl(HOOK_SITE, UI_DISPATCH):
        sys.exit("hook site does not contain bl ui_dispatch")
    struct.pack_into("<I", d, h, bl(HOOK_SITE, CAVE))

    if d[off(CDC_CFG_DESC):off(CDC_CFG_DESC) + 2] != b"\x09\x02" or d[off(CDC_DEV_DESC):off(CDC_DEV_DESC) + 2] != b"\x12\x01":
        sys.exit("USB descriptors not where expected")
    for va, old, new, what in DATA_PATCHES:
        if d[off(va)] != old:
            sys.exit(f"{va:#x} ({what}): expected {old:#04x}, found {d[off(va)]:#04x}")
        d[off(va)] = new

    footer = b"".join(struct.pack(">I", v) for v in fnirsi_iso.compute(d))
    d[-36:] = footer
    assert fnirsi_iso.compute(d) == fnirsi_iso.stored(d)
    open(out_path, "wb").write(d)

    diff = [i for i in range(len(d)) if d[i] != stock[i]]
    print(f"{out_path}: {len(d)} bytes, sha256 {hashlib.sha256(d).hexdigest()}")
    print(f"changed bytes: {len(diff)} (loader {len(loader)} @ {CAVE:#x}, hook @ {HOOK_SITE:#x}, "
          f"{len(DATA_PATCHES)} descriptor bytes, footer 36)")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
