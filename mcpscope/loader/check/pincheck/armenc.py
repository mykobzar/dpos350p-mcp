"""Encoder of a few ARM instructions for the tool's tests (fragments are written as words, the listing looks like objdump)."""
import os, struct

import capstone

M32 = 0xFFFFFFFF
BASE = 0x43100000
_md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)


def imm12(v):
    for rot in range(16):
        x = ((v << (2 * rot)) | (v >> (32 - 2 * rot))) & M32 if rot else v
        if x < 256:
            return (rot << 8) | x
    raise ValueError(hex(v))


def MOV(rd, v): return 0xE3A00000 | rd << 12 | imm12(v)
def LDRLIT(rd, i, j): return 0xE59F0000 | rd << 12 | ((j - i) * 4 - 8)
def BL(frm, to): return 0xEB000000 | (((to - (frm + 8)) >> 2) & 0xFFFFFF)
def B(cond, frm, to): return (cond << 28) | 0x0A000000 | (((to - (frm + 8)) >> 2) & 0xFFFFFF)


BXLR = 0xE12FFF1E


def build(funcs, tmp, extra_lines=None, bin_extra=b"", drop=None, header=True):
    """funcs: [(name, [word | ('d', word)])] consecutive from BASE → (listing, file with a tools/mkplugin.py v1 header).
    drop — index of the function to strike out of the listing (it stays in the file)."""
    a, lines, blob = BASE, ["", "t.elf:     file format elf32-littlearm", "", "", "Disassembly of section .text:", ""], b""
    for k, (name, ws) in enumerate(funcs):
        if k == drop:
            for w in ws:
                blob += struct.pack("<I", w[1] if isinstance(w, tuple) else w)
                a += 4
            continue
        lines.append(f"{a:08x} <{name}>:")
        for w in ws:
            if isinstance(w, tuple):
                lines.append(f"{a:08x}:\t{w[1]:08x} \t.word\t0x{w[1]:08x}")
                blob += struct.pack("<I", w[1])
            else:
                d = list(_md.disasm(struct.pack("<I", w), a))
                lines.append(f"{a:08x}:\t{w:08x} \t{d[0].mnemonic}\t{d[0].op_str}" if d else f"{a:08x}:\t{w:08x} \t.inst")
                blob += struct.pack("<I", w)
            a += 4
        lines.append("")
    lines += extra_lines or []
    lst, b = os.path.join(tmp, "t.lst"), os.path.join(tmp, "t.bin")
    open(lst, "w").write("\n".join(lines) + "\n")
    payload = blob + bin_extra
    hdr = struct.pack("<8I", 0x50434D44, 1, BASE, len(payload), 0,
                      sum(struct.unpack("<%dI" % (len(payload) // 4), payload)) & M32, 0x20250619, 0) if header else b"\0" * 32
    open(b, "wb").write(hdr + payload)
    return lst, b
