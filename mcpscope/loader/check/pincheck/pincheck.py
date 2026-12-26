#!/usr/bin/env python3
"""Processor pin checking tool for a build of the processor program (L1-B; loader spec). Revision 2 — after the L1-B review
(B-1…B-4, S-3…S-5): **the gate is closed by default** — everything the tool did not resolve completely gives exit code 1 and a
line in the "unresolved" list; "0 / 0" is printed only when everything is resolved.

    python3 pincheck.py LISTING.lst --bin FILE.BIN [--notes NOTES.txt] [--src DIR …] [--fw-defs FILE.h …] [--json]

Input: the listing of the built ARM file (`objdump -d`, as the build writes it) and **mandatory** the file itself that goes to
the device.

What is checked and how.
1. The listing is read in full: every line is a label, an ARM instruction (8 hex), a data word, a header or empty; anything else
   (Thumb, a "..." skip, an unintelligible line) — "unresolved". Every listing word is compared with the file; the listing must
   be contiguous without holes; file words outside the listing (header, .data) from the peripheral area — "unresolved".
2. Every function is analysed with capstone along the branch graph (including tables `add pc, pc, rN, lsl #2` and
   `ldr pc, [pc, rN, lsl #2]` with a bound from `cmp rN, #k`, which must be followed by an unsigned bypass of the table — `bhi` or
   the `ls` condition on the jump itself, the flags are not overwritten in between, nothing jumps to the instructions between cmp
   and the jump — return 2 of L4-S, No. 132; the GCC 14 form `add rT, rT, rJ; ldrh r, [rT, rJ]; add pc, …` — only with
   `cmp rJ, #k; bhi` right before it, No. 131). A register value is known bits + a "peripheral tag":
   a value obtained from a constant in the area 0x01C00000…0x01CFFFFF (DS-R11:2945-2981: PIO, CCU, SPI…) is tagged,
   whatever it turns into (addition with an unknown, an unanalysed instruction etc.).
3. Every memory store instruction (STR*, STRD — both words, STM*/PUSH, STREX*, SWP*, VSTR/VSTM/VST*, STC): the address is known
   exactly — a write to PIO is resolved down to the pins and compared with the pin spec table (pins_s0.py); the address is not
   known exactly but tagged — "unresolved"; a tagged value is written to memory (including the stack) — "unresolved".
4. Interprocedurally: arguments r0…r3 — the union over all direct call sites (a function whose address is taken has an unknown
   input); returned r0, r1 — the union over the exits. A tagged value in r0…r3 on a call outside the listing
   (stock firmware, indirect) — "unresolved".
5. Instructions the analysis did not reach — "unresolved" (per function); the coverage "X of Y" is printed.
6. Listing data words from the peripheral area not taken by an analysed load — "unresolved". An unaligned
   window of two adjacent words, each of which is an instruction or a pool literal (a code-section word taken by a [pc, #…] load),
   is not considered a data word if
   no load at an exact address (including an unaligned one) touches that window (return 2 of L4-S, No. 131).
   Only when gate.py asks for it (kit_data_ok=True): the exception for the style kit's five font and colour tables, kit_data.py.
7. Calls of stock firmware code and indirect calls/jumps — "unresolved" until each one is allowed in the notes file
   (`--notes`) by a `call` line with a justification; the file is bound to the listing hash, a line — to the address and the
   instruction word.
8. A PIO write place where the changed bits are not determined by the listing — a mismatch until it is resolved by a `store` line.
Not checked by this tool (always printed in the summary) — the NOT_CHECKED list. Assumptions — the ASSUMPTIONS list.

Exit: 0 — no mismatches and nothing unresolved; 1 — there are some; 2 — input error (no --bin, no file).

Some "unresolved" messages keep their exact text on purpose: tools/c1/app/check/gate_c1.py classifies them by that text
(and the tests in test_check.py match the same text).
"""
import argparse, hashlib, json, os, re, struct, sys

import capstone
from capstone import arm as A

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kit_data  # noqa: E402
import pins_s0 as P  # noqa: E402

M32 = 0xFFFFFFFF
PER_LO, PER_HI = 0x01C00000, 0x01D00000          # peripheral area (DS-R11:2945-2981)
PIO_LO, PIO_HI = 0x01C20800, 0x01C20C00          # PIO (DS-R11:2955)
FW_LO, FW_HI = 0x40000000, 0x43000000            # stock firmware image (eGON.EXE at 0x40000000)
MAX_ROUNDS, MAX_STEPS = 40, 400000
NOT_CHECKED = [
    "length of delays (the delay implementation on the device) — not checked by this tool (review S-3)",
    "what the stock firmware code does with the pins — only by the justification of the allowed calls in the notes file",
    "that the image is built from sources that passed the port E test — checked by gate.py by rebuilding (reviews S-4, P1-4)",
    "a peripheral pointer returned by a stock firmware function (the return of an external call is considered untagged; review P1-6)",
    "a write into the stock firmware code area (self-modification of own code is checked; review P1-5)",
    "a function in the data section (.data) whose address is passed to an allowed stock firmware call as a handler — not analysed (review P2-3)",
]
ASSUMPTIONS = [
    "the code follows AAPCS: a call preserves r4…r11 and sp",
    "memory holds no peripheral addresses except tagged values written there (such a write is \"unresolved\") and image "
    "words from the peripheral area (each one not taken by an analysed load is \"unresolved\")",
    "a peripheral address is obtained only from a constant in the area 0x01C00000…0x01CFFFFF (not by adding numbers outside it)",
]


# ---- value: (src, keep, one, unk, per). Bit: from mem[src] (keep) | known 1 (one) | unknown (unk) | known 0.
def per_c(c):
    return PER_LO <= (c & M32) < PER_HI


def const(c, per=False):
    c &= M32
    return (None, 0, c, 0, bool(per) or per_c(c))


TOP = (None, 0, 0, M32, False)
RET = ("RET", 0, 0, M32, False)                          # lr at function entry: the return address (P1-3)
LR_SLOT = -1                                             # pseudo-register: the lr value saved on the stack
TTOP = (None, 0, 0, M32, True)


def top(per=False):
    return TTOP if per else TOP


def is_const(v):
    return v[0] is None and v[1] == 0 and v[3] == 0


def zeros(v):
    return ~v[2] & ~v[3] & ~v[1] & M32


def join(a, b):
    if a == b:
        return a
    per = a[4] or b[4]
    if a[0] != b[0] and (a[1] or b[1]):
        one = a[2] & b[2]
        return (None, 0, one, M32 & ~one & ~(zeros(a) & zeros(b)), per)
    keep = a[1] & b[1]
    one = a[2] & b[2] & ~keep
    unk = M32 & ~keep & ~one & ~(zeros(a) & zeros(b))
    return (a[0] if keep else None, keep, one, unk, per)


def shl(v, n):
    if n >= 32:
        return const(0, v[4])
    return (None, 0, (v[2] << n) & M32, ((v[3] | v[1]) << n) & M32, v[4])


def shr(v, n):
    if n >= 32:
        return const(0, v[4])
    return (None, 0, v[2] >> n, (v[3] | v[1]) >> n, v[4])


def v_or(a, b):
    per = a[4] or b[4]
    one = (a[2] | b[2]) & M32
    za, zb = zeros(a), zeros(b)
    if a[0] is not None and b[0] is not None and a[0] != b[0]:
        return (None, 0, one, (a[3] | b[3] | a[1] | b[1]) & ~one & M32, per)
    keep = ((a[1] & zb) | (b[1] & za)) & ~one & M32
    unk = M32 & ~one & ~keep & ~(za & zb)
    src = a[0] if a[0] is not None else b[0]
    return (src if keep else None, keep, one, unk, per)


def v_and_mask(a, m):
    k = a[1] & m
    return (a[0] if k else None, k, a[2] & m, a[3] & m, a[4])


def v_eor(a, b):
    if is_const(a) and is_const(b):
        return const(a[2] ^ b[2], a[4] or b[4])
    known = (zeros(a) | a[2]) & (zeros(b) | b[2]) & M32
    return (None, 0, (a[2] ^ b[2]) & known, M32 & ~known, a[4] or b[4])


def v_add(a, b, sub=False):
    if is_const(a) and is_const(b):
        return const(a[2] - b[2] if sub else a[2] + b[2], a[4] or b[4])
    return top(a[4] or b[4])


# ---- listing
RX_LABEL = re.compile(r"^\s*([0-9a-f]+) <([^>]+)>:\s*$")
RX_LINE = re.compile(r"^\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*(?:\t(.*))?$")
RX_OK = re.compile(r"^(\s*|.*:\s+file format .*|Disassembly of section .*:)$")
RX_DUMP = re.compile(r"^\s*([0-9a-f]+):\t((?:[0-9a-f]{2,8} )+)\s.*$")    # data that objdump prints as a dump
RX_SKIP = re.compile(r"^\t\.\.\.$")                                     # skipped zeros


class ListingError(Exception):
    pass


RX_SECTION = re.compile(r"^Disassembly of section (\S+):$")
HDR_MAGIC = 0x50434D44                                    # "DMCP", tools/mkplugin.py


def _le(groups):
    out = b""
    for g in groups:
        out += int(g, 16).to_bytes(len(g) // 2, "little")
    return out


def parse_listing(path):
    """→ funcs [{name, addr, section, ins: [(addr, word, is_data)]}], words {addr: word}, bad [unresolved lines],
    extra {"bytes": {address: byte} of data as dump/.short/.byte, "elided": [address after "..."], "sections": [names]}."""
    funcs, words, bad, cur, sec = [], {}, [], None, None
    extra = {"bytes": {}, "elided": [], "sections": [], "ascii": {}}
    dumps, starts = [], set()
    pending_elide = False
    for n, ln in enumerate(open(path, encoding="utf-8", errors="replace"), 1):
        ln = ln.rstrip("\n")
        m = RX_SECTION.match(ln)
        if m:
            sec = m.group(1)
            extra["sections"].append(sec)
            continue
        m = RX_LABEL.match(ln)
        if m:
            cur = {"name": m.group(2), "addr": int(m.group(1), 16), "ins": [], "section": sec}
            funcs.append(cur)
            starts.add(cur["addr"])                       # a symbol ends the dump line before it (see "odd last byte" below): without
            continue                                      # this a short last line followed by "..." took its character column for 16 bytes
        m = RX_LINE.match(ln)
        if m:
            a, hx, txt = int(m.group(1), 16), m.group(2).replace(" ", ""), m.group(3) or ""
            if pending_elide:
                extra["elided"].append(a)
                pending_elide = False
            if txt.startswith((".short", ".byte", ".2byte", ".ascii")) and len(hx) in (2, 4):
                for k, byte in enumerate(_le([hx])):
                    extra["bytes"][a + k] = byte
                starts.add(a)
                continue
            if len(hx) != 8:
                kind = "Thumb (16 bits)" if len(hx) == 4 else f"{len(hx) // 2} bytes"
                bad.append(f"line {n}: not a 32-bit ARM word — {kind}: {ln.strip()[:80]}")
                continue
            if cur is None:
                bad.append(f"line {n}: instruction outside a function: {ln.strip()[:80]}")
                continue
            w = int(hx, 16)
            words[a] = w
            starts.add(a)
            cur["ins"].append((a, w, txt.startswith(".word")))
            continue
        m = RX_DUMP.match(ln)
        if m:
            a = int(m.group(1), 16)
            if pending_elide:
                extra["elided"].append(a)
                pending_elide = False
            raw = _le(m.group(2).split())
            for k, byte in enumerate(raw):
                extra["bytes"][a + k] = byte
            dumps.append((a, len(raw), ln.split("\t", 1)[1]))
            starts.add(a)
            continue
        if RX_SKIP.match(ln):
            pending_elide = True
            continue
        if RX_OK.match(ln):
            continue
        bad.append(f"line {n}: not parsed: {ln.strip()[:80]}")
    # an odd last byte of a dump line is shown by objdump only in the character column: the number of bytes in a line is up to
    # the next line; missing bytes are checked by the character (printable — the same, otherwise ".")
    order = sorted(starts)
    import bisect
    for a, nraw, tail in dumps:
        k = bisect.bisect_right(order, a)
        if k >= len(order):
            continue
        nb = order[k] - a
        if nb <= nraw or nb > 16:
            continue
        asc = tail[-nb:]
        for j in range(nraw, nb):
            extra["ascii"][a + j] = asc[j]
    return funcs, words, bad, extra


def parse_sections(path):
    """`objdump -h` → {name: (VMA, size, is code)}."""
    out, last = {}, None
    rx = re.compile(r"^\s*\d+\s+(\S+)\s+([0-9a-f]{8})\s+([0-9a-f]{8})\s+[0-9a-f]{8}\s+[0-9a-f]{8}\s+2\*\*\d+")
    for ln in open(path, encoding="utf-8", errors="replace"):
        m = rx.match(ln)
        if m:
            last = m.group(1)
            out[last] = [int(m.group(3), 16), int(m.group(2), 16), False]
        elif last and "CODE" in ln:
            out[last][2] = True
    return {k: tuple(v) for k, v in out.items()}


# ---- function
class Fn:
    def __init__(self, f, md, bad, code=True):
        self.f, self.name = f, f["name"]
        self.insns, self.data = {}, set()
        for a, w, is_data in f["ins"]:
            if is_data or not code:
                self.data.add(a)
                continue
            ds = list(md.disasm(struct.pack("<I", w), a))
            if not ds:
                bad.append(f"{self.name} {a:08x}: word {w:08x} does not disassemble as ARM")
                continue
            self.insns[a] = ds[0]
        self.addrs = sorted(self.insns)
        self.lo = f["ins"][0][0] if f["ins"] else f["addr"]
        self.hi = (f["ins"][-1][0] + 4) if f["ins"] else f["addr"]
        self.saves_lr = False                             # the prologue saves lr on the stack (a pop {pc} return is allowed)
        for a in self.addrs[:3]:
            i = self.insns[a]
            if i.id == A.ARM_INS_PUSH or (i.id == A.ARM_INS_STMDB and i.operands[0].reg == A.ARM_REG_SP):
                self.saves_lr = any(o.type == A.ARM_OP_REG and o.reg == A.ARM_REG_LR for o in i.operands)
                break


def regs_rw(i):
    """(read, written). capstone 5.0.7 shows the destination registers of mrc/mrrc as read — corrected."""
    if i.id in (A.ARM_INS_MRRC, A.ARM_INS_MRRC2, A.ARM_INS_MRC, A.ARM_INS_MRC2):
        return [], [o.reg for o in i.operands if o.type == A.ARM_OP_REG]
    try:
        return i.regs_access()
    except capstone.CsError:
        return None, None


def cond(i):
    return i.cc not in (A.ARM_CC_AL, A.ARM_CC_INVALID)


STORE_ONE = {A.ARM_INS_STR: 4, A.ARM_INS_STRB: 1, A.ARM_INS_STRH: 2, A.ARM_INS_STRT: 4, A.ARM_INS_STRBT: 1,
             A.ARM_INS_STRHT: 2, A.ARM_INS_STL: 4, A.ARM_INS_STLB: 1, A.ARM_INS_STLH: 2}
STORE_EX = {A.ARM_INS_STREX: 4, A.ARM_INS_STREXB: 1, A.ARM_INS_STREXH: 2, A.ARM_INS_STLEX: 4, A.ARM_INS_STLEXB: 1,
            A.ARM_INS_STLEXH: 2}
STM_MODES = {A.ARM_INS_STM: "ia", A.ARM_INS_STMIB: "ib", A.ARM_INS_STMDA: "da", A.ARM_INS_STMDB: "db",
             A.ARM_INS_PUSH: "db"}
LDM_IDS = {A.ARM_INS_LDM: "ia", A.ARM_INS_LDMIB: "ib", A.ARM_INS_LDMDA: "da", A.ARM_INS_LDMDB: "db",
           A.ARM_INS_POP: "ia"}
LOAD_ONE = {A.ARM_INS_LDR: None, A.ARM_INS_LDRB: 0xFF, A.ARM_INS_LDRH: 0xFFFF, A.ARM_INS_LDRT: None,
            A.ARM_INS_LDRBT: 0xFF, A.ARM_INS_LDRHT: 0xFFFF, A.ARM_INS_LDREX: None, A.ARM_INS_LDREXB: 0xFF,
            A.ARM_INS_LDREXH: 0xFFFF, A.ARM_INS_LDA: None, A.ARM_INS_LDAB: 0xFF, A.ARM_INS_LDAH: 0xFFFF,
            A.ARM_INS_LDAEX: None, A.ARM_INS_LDRSB: "s", A.ARM_INS_LDRSH: "s", A.ARM_INS_LDRSBT: "s",
            A.ARM_INS_LDRSHT: "s"}
ARG_REGS = (A.ARM_REG_R0, A.ARM_REG_R1, A.ARM_REG_R2, A.ARM_REG_R3)
CLOBBER = (A.ARM_REG_R0, A.ARM_REG_R1, A.ARM_REG_R2, A.ARM_REG_R3, A.ARM_REG_R12, A.ARM_REG_LR)


class Ctx:
    """State of one analysis round over the whole program."""

    def __init__(self, fns, words, args, rets, taken, image=None, clob=None):
        self.fns, self.words, self.args, self.rets, self.taken = fns, words, args, rets, taken
        self.clob = clob or {}                            # function address → registers it may clobber
        self.code_ranges = [(fn.lo, fn.hi) for fn in fns]
        self.image = image                                # (file bytes, listing offset in the file, listing start address)
        self.by_addr = {fn.addrs[0]: fn for fn in fns}
        self.where_fn = {a: fn for fn in fns for a in fn.addrs}
        self.new_args, self.new_rets = {}, {}
        self.unres, self.ext_calls, self.stores = [], {}, {}
        self.visited, self.loaded_data, self.new_taken = set(), set(), set()
        self.tables = []                                  # (address, length) of the jump tables read
        self.add_pre = {}                                 # address of `add rD, rN, rM` → value of rN before the instruction (union)
        self.fused = []                                   # ((addresses after cmp … jump), place) of tables: not branch targets
        self.targets = set()                              # branch targets inside functions (all found by the analysis)
        self.load_spans = set()                           # (address, width) of exact-address loads that are not listing words
        self.wide = set()                                 # (address, bytes) of loads of 4 bytes or more; (base, 0): offset unknown (kit_data)
        self.wide_at = {}                                 # address of such a load → True if its address was unknown at least once
        self.wide_exact = set()                           # (such a load, register, exact address of the word it takes)
        self.kit_want = lambda v: False                   # kit_data: which constants to record
        self.kit_const = set()                            # (instruction, register, constant after it)
        self.succ = {}                                    # instruction → next instructions of the same function
        self.pool = set()                                 # literal pool words: taken by a [pc, #…] load in a code section

    def u(self, msg):
        if msg not in self.unres:
            self.unres.append(msg)


def where(fn, i):
    return f"{fn.name}+0x{i.address - fn.f['addr']:x} ({i.address:08x}: {i.mnemonic} {i.op_str})"


def val(st, r, i=None):
    if r == A.ARM_REG_PC and i is not None:
        return const(i.address + 8)
    return st.get(r, TOP)


def op_value(op, st, i):
    if op.type == A.ARM_OP_IMM:
        return const(op.imm)
    if op.type == A.ARM_OP_REG:
        v = val(st, op.reg, i)
        t, n = op.shift.type, op.shift.value
        if t in (0, A.ARM_SFT_INVALID) or (t == A.ARM_SFT_LSL and n == 0):
            return v
        if t == A.ARM_SFT_LSL:
            return shl(v, n)
        if t == A.ARM_SFT_LSR:
            return shr(v, n)
        return top(v[4])
    return TOP


def mem_addr(op, st, i):
    """Exact address of a memory operand (without post-index) → (int | None, is tagged)."""
    b = val(st, op.mem.base, i)
    per = b[4]
    if op.mem.index:
        x = val(st, op.mem.index, i)
        per = per or x[4]
        if op.shift.type == A.ARM_SFT_LSL and op.shift.value:
            x = shl(x, op.shift.value)
        elif op.shift.type not in (0, A.ARM_SFT_INVALID):
            x = top(x[4])
        a = v_add(b, x, op.subtracted)
    else:
        a = v_add(b, const(op.mem.disp))
    return (a[2] if is_const(a) else None), per or a[4]


def store_one(ctx, fn, i, addr, per, width, v, label=""):
    if addr is None:
        if per:
            ctx.u(f"store{label} to a tagged address not exactly known: {where(fn, i)}")
        elif v[4]:
            ctx.u(f"tagged value is written to memory{label}: {where(fn, i)}")
        return
    if any(lo <= addr < hi for lo, hi in ctx.code_ranges):
        ctx.u(f"write into own code area 0x{addr:08x} (self-modification): {where(fn, i)}")
    if PIO_LO <= addr < PIO_HI:
        key = (i.address, addr)
        old = ctx.stores.get(key)
        ctx.stores[key] = (where(fn, i), addr, width, v if old is None else join(old[3], v), i.address)
    elif v[4]:
        ctx.u(f"tagged value is written to memory 0x{addr:08x}{label}: {where(fn, i)}")


def call_effect(ctx, fn, i, st, tgt, tail=False):
    """Call or tail jump to address tgt (int | None)."""
    if tgt is not None and tgt in ctx.by_addr:
        vals = tuple(val(st, r) for r in ARG_REGS)
        cur = ctx.new_args.get(tgt)
        ctx.new_args[tgt] = vals if cur is None else tuple(join(a, b) for a, b in zip(cur, vals))
        ret = ctx.rets.get(tgt, (TOP, TOP))
        if tail:
            _add_ret(ctx, fn, ret)
            return
    else:
        if tgt is not None and tgt in ctx.where_fn:
            ctx.u(f"jump into another function 0x{tgt:08x}: {where(fn, i)}")
        kind = ("stock firmware" if FW_LO <= tgt < FW_HI else "outside the listing") if tgt is not None else "indirect"
        ctx.ext_calls[i.address] = (where(fn, i), kind, tgt)
        for r in ARG_REGS:
            if val(st, r)[4]:
                ctx.u(f"tagged value in {i.reg_name(r)} goes into an \"{kind}\" call: {where(fn, i)}")
        ret = (TOP, TOP)
        if tail:
            return
    regs = ctx.clob.get(tgt, set(CLOBBER)) if tgt is not None and tgt in ctx.by_addr else set(CLOBBER)
    for r in regs | {A.ARM_REG_LR}:
        st[r] = TOP
    for r, v in zip((A.ARM_REG_R0, A.ARM_REG_R1), ret):
        if r in regs:
            st[r] = v


def _add_ret(ctx, fn, r):
    cur = ctx.new_rets.get(fn.addrs[0])
    ctx.new_rets[fn.addrs[0]] = r if cur is None else tuple(join(a, b) for a, b in zip(cur, r))


def note_return(ctx, fn, st):
    _add_ret(ctx, fn, (val(st, A.ARM_REG_R0), val(st, A.ARM_REG_R1)))


# Instructions that certainly do not change the flags without the S suffix (return 3 of L4-S, review M-1): only these are allowed
# between cmp and the table jump; everything else (MSR — capstone 5 does not mark its flag write, comparisons, SVC, coprocessor, …)
# counts as a flag write.
NOFLAG_IDS = {A.ARM_INS_ADD, A.ARM_INS_SUB, A.ARM_INS_RSB, A.ARM_INS_MOV, A.ARM_INS_MVN, A.ARM_INS_MOVW, A.ARM_INS_MOVT,
              A.ARM_INS_AND, A.ARM_INS_ORR, A.ARM_INS_EOR, A.ARM_INS_BIC, A.ARM_INS_LSL, A.ARM_INS_LSR, A.ARM_INS_ASR,
              A.ARM_INS_LDR, A.ARM_INS_LDRB, A.ARM_INS_LDRH, A.ARM_INS_LDRSB, A.ARM_INS_LDRSH, A.ARM_INS_STR, A.ARM_INS_STRB,
              A.ARM_INS_STRH, A.ARM_INS_UXTB, A.ARM_INS_UXTH, A.ARM_INS_NOP}


def _writes_flags(p):
    if p.id not in NOFLAG_IDS or getattr(p, "update_flags", False):
        return True
    _, w = regs_rw(p)
    return w is None or A.ARM_REG_CPSR in w


def table_bound(ctx, fn, use, reg, jump):
    """Jump table bound (return 2 of L4-S, No. 131/No. 132 — stricter than before): `cmp reg, #k` (unconditional, no shift) up to 4
    instructions above `use` (the instruction reading the index), the instructions from cmp to the jump `jump` are contiguous, and an
    index > k (unsigned) does not reach the table: between cmp and use there is a `bhi` (leads past the table) or the jump itself is
    `…ls`. Between cmp and the jump the flags are not overwritten, reg does not change between cmp and use, the only other branch is
    this bhi; the instructions from use to the jump are unconditional or `ls`. Nothing jumps to the instructions after cmp up to and
    including the jump (ctx.fused, checked in analyze). → k or None."""
    iu, ij = fn.addrs.index(use.address), fn.addrs.index(jump.address)
    if ij < iu:
        return None
    for x in range(iu, ij + 1):
        p = fn.insns[fn.addrs[x]]
        if x > iu and fn.addrs[x] != fn.addrs[x - 1] + 4:
            return None
        if p.cc not in (A.ARM_CC_AL, A.ARM_CC_INVALID, A.ARM_CC_LS) or (x < ij and _writes_flags(p)):
            return None
    guard = jump.cc == A.ARM_CC_LS
    for j in range(iu - 1, max(-1, iu - 5), -1):
        a = fn.addrs[j]
        if a != fn.addrs[j + 1] - 4:
            return None
        p = fn.insns[a]
        if p.id == A.ARM_INS_CMP and not cond(p) and len(p.operands) == 2 and p.operands[0].type == A.ARM_OP_REG \
                and p.operands[0].reg == reg and p.operands[0].shift.type in (0, A.ARM_SFT_INVALID) \
                and p.operands[1].type == A.ARM_OP_IMM and p.operands[1].imm >= 0:
            if not guard:
                return None
            ctx.fused.append((tuple(fn.addrs[j + 1:ij + 1]), where(fn, jump)))
            return p.operands[1].imm
        if p.id == A.ARM_INS_B and p.cc == A.ARM_CC_HI and p.operands and p.operands[0].type == A.ARM_OP_IMM:
            guard = True
            continue
        _, w = regs_rw(p)
        if w is None or reg in w or A.ARM_REG_PC in w or _writes_flags(p):
            return None
    return None


def img_bytes(ctx, addr, n):
    if ctx.image is None:
        return None
    data, off, a0 = ctx.image
    o = off + (addr - a0)                                 # only the loaded part: not below the load address (not the header), not past the end
    return data[o:o + n] if addr >= a0 and off <= o and o + n <= len(data) else None


def guarded_bound(fn, q, reg):
    """Index bound of form B (return 2 of L4-S, No. 131): strictly `cmp reg, #k; bhi …` right above q (between cmp and q only
    this bhi; none of the instructions writes reg or the flags) → k; otherwise None. bhi leads reg > k (unsigned) past the table."""
    idx = fn.addrs.index(q.address)
    if idx < 2:
        return None
    a1, a0 = fn.addrs[idx - 1], fn.addrs[idx - 2]
    if a1 != q.address - 4 or a0 != q.address - 8:
        return None
    b, c = fn.insns[a1], fn.insns[a0]
    if not (b.id == A.ARM_INS_B and b.cc == A.ARM_CC_HI and b.operands and b.operands[0].type == A.ARM_OP_IMM):
        return None
    if not (c.id == A.ARM_INS_CMP and not cond(c) and len(c.operands) == 2 and c.operands[0].type == A.ARM_OP_REG
            and c.operands[0].reg == reg and c.operands[0].shift.type in (0, A.ARM_SFT_INVALID)
            and c.operands[1].type == A.ARM_OP_IMM and c.operands[1].imm >= 0):
        return None
    return c.operands[1].imm


def offset_table(ctx, fn, i, st, reg):
    """switch GCC: `cmp rJ, #k; …; [add rI, rJ, rJ;] ldr{b,h,sh} reg, [rT, rI]; add pc, pc, reg, lsl #2` —
    targets = pc + 8 + 4·table[j], j = 0…k; the table is read from the file. Not this form → None.
    Form B (GCC 14 when short of registers; return 2 of L4-S, No. 131): `cmp rJ, #k; bhi …; add rT, rT, rJ; ldr{h,sh} reg,
    [rT, rJ]; add pc, pc, reg, lsl #2` — element address (T + J) + J = T + 2·J, the same as T + rI with rI = J + J. T is the value
    of rT before `add` (union over all passes through this instruction), the bound — only `guarded_bound`; the four instructions
    are contiguous, all unconditional, nothing jumps to `ldr` or to the table jump (checked in analyze — ctx.fused)."""
    idx = fn.addrs.index(i.address)
    if idx == 0:
        return None
    p = fn.insns[fn.addrs[idx - 1]]
    if p.id not in (A.ARM_INS_LDRB, A.ARM_INS_LDRH, A.ARM_INS_LDRSH) or p.operands[0].reg != reg:
        return None
    m = p.operands[1]
    if m.type != A.ARM_OP_MEM or not m.mem.index or m.subtracted or m.shift.type not in (0, A.ARM_SFT_INVALID):
        return None
    size = 1 if p.id == A.ARM_INS_LDRB else 2
    q = fn.insns.get(fn.addrs[idx - 2]) if size == 2 and idx >= 2 else None
    form_b = bool(q and q.id == A.ARM_INS_ADD and len(q.operands) == 3 and not q.update_flags
                  and all(o.type == A.ARM_OP_REG for o in q.operands) and q.operands[2].shift.type in (0, A.ARM_SFT_INVALID)
                  and q.operands[0].reg == q.operands[1].reg == m.mem.base and q.operands[2].reg == m.mem.index
                  and m.mem.base != m.mem.index and m.mem.base != A.ARM_REG_PC and m.mem.index != A.ARM_REG_PC
                  and q.address + 4 == p.address and p.address + 4 == i.address
                  and not (cond(q) or cond(p) or cond(i)) and not p.writeback)
    if form_b:
        tb = ctx.add_pre.get(q.address)
        rj = m.mem.index
        k = guarded_bound(fn, q, rj)
        if tb is None or not is_const(tb) or k is None:
            return None
        ctx.fused.append((tuple(fn.addrs[fn.addrs.index(q.address) - 1:idx + 1]), where(fn, i)))
    else:
        tb = val(st, m.mem.base, p) if m.mem.base != reg else None
        if tb is None or not is_const(tb):
            return None
        ri, rj = m.mem.index, m.mem.index
        if size == 2:
            if not (q and q.id == A.ARM_INS_ADD and len(q.operands) == 3 and q.operands[0].reg == ri
                    and q.operands[1].type == A.ARM_OP_REG and q.operands[2].type == A.ARM_OP_REG
                    and q.operands[1].reg == q.operands[2].reg and q.operands[2].shift.type in (0, A.ARM_SFT_INVALID)):
                return None
            rj = q.operands[1].reg
            k = table_bound(ctx, fn, q, rj, i)
        else:
            k = table_bound(ctx, fn, p, rj, i)
        if k is None:
            return None
    raw = img_bytes(ctx, tb[2], size * (k + 1))
    if raw is None:
        return None
    ctx.tables.append((tb[2], size * (k + 1)))
    nxt = i.address + 4                                   # the instruction after the jump is not executed (pc + 8): a filler
    if nxt in fn.insns and fn.insns[nxt].mnemonic == "nop":
        ctx.visited.add(nxt)
    fmt = {1: "B", 2: "h" if p.id == A.ARM_INS_LDRSH else "H"}[size]
    ents = struct.unpack("<%d%s" % (k + 1, fmt), raw)
    ts = [(i.address + 8 + 4 * e) & M32 for e in ents]
    bad = [t for t in ts if not (fn.lo <= t < fn.hi)]
    if bad:
        ctx.u(f"jump table leads out of the function (0x{bad[0]:08x}): {where(fn, i)}")
    return [t for t in ts if fn.lo <= t < fn.hi]


def transfer(ctx, fn, i, st):
    """Changes st; → (whether execution continues in order, [targets inside the function])."""
    ops, iid, W = i.operands, i.id, where(fn, i)
    ctx.visited.add(i.address)
    before = dict(st)

    def restore_if_cond():
        if cond(i):
            for r in set(before) | set(st):
                st[r] = join(before.get(r, TOP), st.get(r, TOP))

    if iid in (A.ARM_INS_BL, A.ARM_INS_BLX):
        if ops and ops[0].type == A.ARM_OP_IMM:
            tgt = ops[0].imm
        else:
            v = val(st, ops[0].reg, i)
            tgt = v[2] if is_const(v) else None
        call_effect(ctx, fn, i, st, tgt)
        restore_if_cond()
        return True, []
    if iid == A.ARM_INS_B:
        t = ops[0].imm
        if fn.lo <= t < fn.hi:
            return cond(i), [t]
        call_effect(ctx, fn, i, st, t, tail=True)
        st.clear()
        st.update(before)
        return cond(i), []
    if iid == A.ARM_INS_BX:
        r = ops[0].reg
        if r == A.ARM_REG_LR and val(st, r) == RET:
            note_return(ctx, fn, st)
            return cond(i), []
        if r == A.ARM_REG_LR:
            ctx.u(f"bx lr, but lr is not the return address (overwritten after entry): {W}")
        v = val(st, r, i)
        call_effect(ctx, fn, i, st, v[2] if is_const(v) else None, tail=True)
        st.clear()
        st.update(before)
        return cond(i), []

    _, wr = regs_rw(i)
    if wr is not None and A.ARM_REG_PC in wr:
        if iid == A.ARM_INS_ADD and len(ops) == 3 and ops[1].type == A.ARM_OP_REG and ops[1].reg == A.ARM_REG_PC \
                and ops[2].type == A.ARM_OP_REG and ops[2].shift.type == A.ARM_SFT_LSL and ops[2].shift.value == 2:
            ts = offset_table(ctx, fn, i, st, ops[2].reg)
            if ts is not None:
                return cond(i), ts
            k = table_bound(ctx, fn, i, ops[2].reg, i)
            if k is None:
                ctx.u(f"jump table without a bound: {W}")
                return cond(i), []
            if i.address + 4 in fn.insns and fn.insns[i.address + 4].mnemonic == "nop":
                ctx.visited.add(i.address + 4)
            return cond(i), [i.address + 8 + 4 * n for n in range(k + 1)]
        if iid == A.ARM_INS_LDR and len(ops) == 2 and ops[1].type == A.ARM_OP_MEM and ops[1].mem.base == A.ARM_REG_PC \
                and ops[1].mem.index and ops[1].shift.type == A.ARM_SFT_LSL and ops[1].shift.value == 2 \
                and not ops[1].subtracted:
            k = table_bound(ctx, fn, i, ops[1].mem.index, i)
            if k is None:
                ctx.u(f"jump table without a bound: {W}")
                return cond(i), []
            ts = []
            for n in range(k + 1):
                ea = i.address + 8 + 4 * n
                if ea not in ctx.words:
                    ctx.u(f"jump table goes beyond the listing: {W}")
                    break
                ctx.loaded_data.add(ea)
                t = ctx.words[ea]
                if fn.lo <= t < fn.hi:
                    ts.append(t)
                else:
                    ctx.u(f"jump table leads out of the function (0x{t:08x}): {W}")
            return cond(i), ts
        if iid in LDM_IDS:
            regs = [o.reg for o in ops if o.type == A.ARM_OP_REG]
            base = A.ARM_REG_SP if iid == A.ARM_INS_POP else regs[0]
            if base == A.ARM_REG_SP and st.get(LR_SLOT) == RET:
                note_return(ctx, fn, st)                  # pc from the slot where lr was saved = the return address (AAPCS)
                return cond(i), []
            if base == A.ARM_REG_SP:
                ctx.u(f"return via pop {{pc}}, but the saved lr is not the return address: {W}")
        if iid == A.ARM_INS_MOV and len(ops) == 2 and ops[1].type == A.ARM_OP_REG and ops[1].reg == A.ARM_REG_LR \
                and val(st, A.ARM_REG_LR) == RET:
            note_return(ctx, fn, st)
            return cond(i), []
        call_effect(ctx, fn, i, st, None, tail=True)     # mov pc, rN; ldr pc, [...] — indirect jump
        st.clear()
        st.update(before)
        return cond(i), []

    if iid == A.ARM_INS_ADD and len(ops) == 3 and all(o.type == A.ARM_OP_REG for o in ops):
        v = val(st, ops[1].reg, i)                        # for a form B table (offset_table): rT before `add rT, rT, rJ`
        old = ctx.add_pre.get(i.address)
        ctx.add_pre[i.address] = v if old is None else join(old, v)
    _body(ctx, fn, i, st, W)
    restore_if_cond()
    return True, []


def _note_wide(ctx, i, st, mems):
    """Records loads of 4 bytes or more for kit_data.py; changes nothing in the analysis."""
    iid, ops, mn = i.id, i.operands, i.mnemonic
    if iid in LOAD_ONE and LOAD_ONE[iid] is not None or not mn.startswith(("ld", "vld", "swp")):
        return                                            # byte and half-word loads, pop, everything that is not a load
    a, n, regs = None, 0, []
    if iid in LDM_IDS:
        regs, b, n = [ops[0].reg], val(st, ops[0].reg, i), 4 * (len(ops) - 1)
        if is_const(b):
            a = (b[2] + {"ia": 0, "ib": 4, "da": 4 - n, "db": -n}[LDM_IDS[iid]]) & M32
    elif mems:
        m = mems[0].mem
        regs, n = [r for r in (m.base, m.index) if r], 4 if iid in LOAD_ONE else 8 if iid == A.ARM_INS_LDRD else 64
        if getattr(i, "post_index", False):
            b = val(st, m.base, i)
            regs, a = [m.base], b[2] if is_const(b) else None
        else:
            a = mem_addr(mems[0], st, i)[0]
    elif ops and ops[0].type == A.ARM_OP_REG:             # vldm: from the base on, the length is not analysed
        regs = [ops[0].reg]
    if a is not None:
        ctx.wide.add((a, n))
        rs = [o.reg for o in ops if o.type == A.ARM_OP_REG][1 if iid in LDM_IDS else 0:]
        ctx.wide_exact.update((i.address, r, a + 4 * k) for k, r in enumerate(rs[:n // 4]))
    else:
        ctx.wide.update((val(st, r, i)[2], 0) for r in regs if is_const(val(st, r, i)))
    ctx.wide_at[i.address] = ctx.wide_at.get(i.address, False) or a is None and A.ARM_REG_SP not in regs


def _body(ctx, fn, i, st, W):
    ops, iid = i.operands, i.id
    mems = [o for o in ops if o.type == A.ARM_OP_MEM]
    _note_wide(ctx, i, st, mems)
    # ---- memory writes
    if iid in STORE_ONE or iid in STORE_EX:
        width = STORE_ONE.get(iid) or STORE_EX.get(iid)
        rt = ops[1].reg if iid in STORE_EX else ops[0].reg
        vt = val(st, rt, i)
        if iid in STORE_EX:
            st[ops[0].reg] = (None, 0, 0, 1, False)
        if rt == A.ARM_REG_LR and mems[0].mem.base == A.ARM_REG_SP:
            st[LR_SLOT] = vt
        _store_at(ctx, fn, i, st, mems[0], [(rt, width, vt)])
        return
    if iid in (A.ARM_INS_STRD, A.ARM_INS_STREXD, A.ARM_INS_STLEXD):
        regs = [o.reg for o in ops if o.type == A.ARM_OP_REG]
        if iid != A.ARM_INS_STRD:
            st[regs[0]] = (None, 0, 0, 1, False)
            regs = regs[1:]
        _store_at(ctx, fn, i, st, mems[0], [(regs[0], 4, val(st, regs[0], i)), (regs[1], 4, val(st, regs[1], i))])
        return
    if iid in STM_MODES:
        regs = [o.reg for o in ops if o.type == A.ARM_OP_REG]
        base = A.ARM_REG_SP if iid == A.ARM_INS_PUSH else regs[0]
        lst = regs if iid == A.ARM_INS_PUSH else regs[1:]
        b = val(st, base, i)
        mode, n = STM_MODES[iid], len(lst)
        start = {"ia": 0, "ib": 4, "da": -4 * (n - 1), "db": -4 * n}[mode]
        for k, r in enumerate(lst):
            a = (b[2] + start + 4 * k) & M32 if is_const(b) else None
            store_one(ctx, fn, i, a, b[4], 4, val(st, r, i), f" (STM, {i.reg_name(r)})")
        if base == A.ARM_REG_SP and A.ARM_REG_LR in lst:
            st[LR_SLOT] = val(st, A.ARM_REG_LR)           # slot of the saved lr (P1-3)
        if i.writeback or iid == A.ARM_INS_PUSH:
            d = 4 * n if mode in ("ia", "ib") else -4 * n
            st[base] = const(b[2] + d, b[4]) if is_const(b) else top(b[4])
        return
    if iid in (A.ARM_INS_SWP, A.ARM_INS_SWPB):
        a, per = mem_addr(mems[0], st, i)
        store_one(ctx, fn, i, a, per, 4 if iid == A.ARM_INS_SWP else 1, val(st, ops[1].reg, i), " (SWP)")
        st[ops[0].reg] = TOP
        return
    mn = i.mnemonic.split(".")[0]
    if mn.startswith(("vst", "vpush", "stc", "srs")):
        if mems:
            a, per = mem_addr(mems[0], st, i)
        else:
            b = val(st, ops[0].reg, i) if ops and ops[0].type == A.ARM_OP_REG else TOP
            a, per = (b[2] if is_const(b) else None), b[4]
        if (a is not None and PER_LO <= a < PER_HI) or (a is None and per):
            ctx.u(f"VFP/NEON/coprocessor write into the peripheral area — not analysed: {W}")
        _generic(ctx, i, st, W, quiet=True)
        return
    # ---- loads
    if iid in LOAD_ONE or iid == A.ARM_INS_LDRD:
        regs = [o.reg for o in ops if o.type == A.ARM_OP_REG]
        post = getattr(i, "post_index", False)
        if post:
            b = val(st, mems[0].mem.base, i)
            a = b[2] if is_const(b) else None
        else:
            a, _ = mem_addr(mems[0], st, i)
        if a is not None and a in ctx.words and not post and mems[0].mem.base == A.ARM_REG_PC and not mems[0].mem.index \
                and any(lo <= a < hi for lo, hi in ctx.code_ranges):
            ctx.pool.add(a)                               # pool literal (return 3 of L4-S, review M-2)
        if a is not None and a not in ctx.words:         # unaligned or not a listing word (the glued-window exception in check_bin)
            ctx.load_spans.add((a, 8 if iid == A.ARM_INS_LDRD else {None: 4, "s": 2 if iid in (A.ARM_INS_LDRSH,
                               A.ARM_INS_LDRSHT) else 1, 0xFF: 1, 0xFFFF: 2}[LOAD_ONE[iid]]))
        if iid == A.ARM_INS_LDRD:
            vals = [_load_word(ctx, None if a is None else a + 4 * k) for k in range(2)]
        else:
            kind = LOAD_ONE[iid]
            v = _load_word(ctx, a, src_ok=kind is None and iid == A.ARM_INS_LDR)
            if kind == "s":
                v = TOP
            elif kind is not None:
                v = (None, 0, 0, kind, False)
            vals = [v]
        _writeback(i, st, mems[0], post)
        for r, v in zip(regs, vals):
            st[r] = v
        return
    if iid in LDM_IDS:
        regs = [o.reg for o in ops if o.type == A.ARM_OP_REG]
        base = A.ARM_REG_SP if iid == A.ARM_INS_POP else regs[0]
        lst = regs if iid == A.ARM_INS_POP else regs[1:]
        b = val(st, base, i)
        if (i.writeback or iid == A.ARM_INS_POP) and base not in lst:
            d = 4 * len(lst) if LDM_IDS[iid] in ("ia", "ib") else -4 * len(lst)
            st[base] = const(b[2] + d, b[4]) if is_const(b) else top(b[4])
        for r in lst:
            st[r] = st.get(LR_SLOT, TOP) if (r == A.ARM_REG_LR and base == A.ARM_REG_SP) else TOP
        return
    if mems:                                              # another instruction with a memory operand
        _generic(ctx, i, st, W)
        return

    # ---- data processing
    if not ops or ops[0].type != A.ARM_OP_REG:
        _generic(ctx, i, st, W)
        return
    rd = ops[0].reg
    try:
        if iid == A.ARM_INS_MOV and len(ops) == 2:
            st[rd] = op_value(ops[1], st, i)
        elif iid == A.ARM_INS_MOVW:
            st[rd] = const(ops[1].imm)
        elif iid == A.ARM_INS_MVN and len(ops) == 2:
            v = op_value(ops[1], st, i)
            st[rd] = const(~v[2], v[4]) if is_const(v) else top(v[4])
        elif iid == A.ARM_INS_MOVT:
            v = val(st, rd, i)
            st[rd] = const((v[2] & 0xFFFF) | (ops[1].imm << 16), v[4]) if is_const(v) else \
                top(v[4] or per_c(ops[1].imm << 16))
        elif iid in (A.ARM_INS_LSL, A.ARM_INS_LSR) and len(ops) == 3 and ops[2].type == A.ARM_OP_IMM:
            v = val(st, ops[1].reg, i)
            st[rd] = shl(v, ops[2].imm) if iid == A.ARM_INS_LSL else shr(v, ops[2].imm)
        elif iid in (A.ARM_INS_ORR, A.ARM_INS_BIC, A.ARM_INS_AND, A.ARM_INS_EOR, A.ARM_INS_ADD, A.ARM_INS_SUB,
                     A.ARM_INS_RSB):
            if len(ops) == 2:
                a, b = val(st, rd, i), op_value(ops[1], st, i)
            else:
                a, b = val(st, ops[1].reg, i), op_value(ops[2], st, i)
            if iid == A.ARM_INS_ORR:
                r = v_or(a, b)
            elif iid == A.ARM_INS_BIC:
                r = v_and_mask(a, ~b[2] & M32) if is_const(b) else top(a[4] or b[4])
            elif iid == A.ARM_INS_AND:
                r = v_and_mask(a, b[2]) if is_const(b) else (v_and_mask(b, a[2]) if is_const(a) else top(a[4] or b[4]))
            elif iid == A.ARM_INS_EOR:
                r = v_eor(a, b)
            elif iid == A.ARM_INS_ADD:
                r = v_add(a, b)
            elif iid == A.ARM_INS_SUB:
                r = v_add(a, b, True)
            else:
                r = v_add(b, a, True)
            if is_const(r) and r[2] in ctx.by_addr and len(ops) == 3 and ops[1].type == A.ARM_OP_REG \
                    and ops[1].reg == A.ARM_REG_PC:
                ctx.new_taken.add(r[2])                   # adr to a function: the address is taken (input unknown)
            st[rd] = r
        elif iid == A.ARM_INS_UBFX and len(ops) == 4:
            st[rd] = v_and_mask(shr(val(st, ops[1].reg, i), ops[2].imm), (1 << ops[3].imm) - 1)
        elif iid in (A.ARM_INS_UXTB, A.ARM_INS_UXTH) and len(ops) == 2 and ops[1].type == A.ARM_OP_REG \
                and ops[1].shift.type in (0, A.ARM_SFT_INVALID):
            st[rd] = v_and_mask(val(st, ops[1].reg, i), 0xFF if iid == A.ARM_INS_UXTB else 0xFFFF)
        elif iid in (A.ARM_INS_CMP, A.ARM_INS_CMN, A.ARM_INS_TST, A.ARM_INS_TEQ):
            pass
        else:
            _generic(ctx, i, st, W)
    except Exception:
        _generic(ctx, i, st, W)


def _generic(ctx, i, st, W, quiet=False):
    """An instruction the analysis does not model: the written registers become unknown, and tagged if any input is tagged."""
    rd, wr = regs_rw(i)
    if rd is None:
        ctx.u(f"capstone gave no registers for the instruction: {W}")
        for r in list(st):
            st[r] = TTOP
        return
    per = any(val(st, r, i)[4] for r in rd)
    for r in wr:
        st[r] = top(per)
    if per and i.mnemonic.startswith("v") and not quiet:
        ctx.u(f"a tagged value goes into a VFP/NEON register: {W}")


def _load_word(ctx, a, src_ok=True):
    if a is None:
        return TOP
    if a in ctx.words:
        ctx.loaded_data.add(a)
        return const(ctx.words[a])
    if PIO_LO <= a < PIO_HI and src_ok:
        return (a, M32, 0, 0, False)
    return TOP


def _store_at(ctx, fn, i, st, mem, items):
    post = getattr(i, "post_index", False)
    if post:
        b = val(st, mem.mem.base, i)
        a, per = (b[2] if is_const(b) else None), b[4]
    else:
        a, per = mem_addr(mem, st, i)
    for k, (r, width, v) in enumerate(items):
        store_one(ctx, fn, i, None if a is None else (a + 4 * k) & M32, per, width, v,
                  f" ({i.reg_name(r)})" if len(items) > 1 else "")
    _writeback(i, st, mem, post)


def _writeback(i, st, mem, post):
    if not (i.writeback or post):
        return
    base = mem.mem.base
    b = val(st, base, i)
    if post:
        o = i.operands[-1]
        if o.type == A.ARM_OP_IMM:
            d = const(-o.imm if o.subtracted else o.imm)
        elif o.type == A.ARM_OP_REG:
            d = op_value(o, st, i)
            if o.subtracted:
                d = v_add(const(0), d, True)
        else:
            d = TOP
        r = v_add(b, d)
        st[base] = r if is_const(r) else top(b[4] or d[4])
    else:
        a, per = mem_addr(mem, st, i)
        st[base] = const(a, per) if a is not None else top(per)


def analyze_fn(ctx, fn, entry):
    starts = {fn.addrs[0]}
    pos = {a: k for k, a in enumerate(fn.addrs)}
    for a in fn.addrs:
        i = fn.insns[a]
        if i.id == A.ARM_INS_B and i.operands[0].type == A.ARM_OP_IMM and fn.lo <= i.operands[0].imm < fn.hi:
            starts.add(i.operands[0].imm)
    state_in = {fn.addrs[0]: {**entry, A.ARM_REG_LR: RET}}
    work = [fn.addrs[0]]
    steps = 0
    while work:
        a = work.pop()
        st = dict(state_in[a])
        k = pos[a]
        while k < len(fn.addrs):
            steps += 1
            if steps > MAX_STEPS:
                ctx.u(f"{fn.name}: analysis step limit — fixed point not reached")
                return
            a = fn.addrs[k]
            fall, targets = transfer(ctx, fn, fn.insns[a], st)
            ctx.kit_const.update((a, r, v[2]) for r, v in st.items() if is_const(v) and ctx.kit_want(v[2]))
            ctx.succ.setdefault(a, set()).update([t for t in targets if t in pos] + ([a + 4] if fall and a + 4 in pos else []))
            for t in targets:
                ctx.targets.add(t)
                if t in pos:
                    starts.add(t)
                    _merge(state_in, t, st, work)
                else:
                    ctx.u(f"{fn.name}: branch target 0x{t:08x} is not a listing instruction")
            k += 1
            if fall and k >= len(fn.addrs):
                ctx.u(f"code falls through from the end of function {fn.name} after {a:08x} into the next label (review P2-1)")
                break
            if not fall:
                break
            if fn.addrs[k] != a + 4:
                ctx.u(f"{fn.name}: code runs on in order into data after {a:08x}")
                break
            if fn.addrs[k] in starts:
                _merge(state_in, fn.addrs[k], st, work)
                break


def _merge(state_in, t, st, work):
    old = state_in.get(t)
    if old is None:
        state_in[t] = dict(st)
        work.append(t)
        return
    new = {r: join(old.get(r, TOP), st.get(r, TOP)) for r in set(old) | set(st)}
    if new != old:
        state_in[t] = new
        if t not in work:
            work.append(t)


# ---- manual notes file (S-5): bound to the listing hash, every line — to the address and the instruction word
def load_notes(path, lst_sha, words, bad):
    empty = {"store": {}, "call": {}, "pending": {}}
    if not path:
        return empty
    notes, have_sha = {"store": {}, "call": {}, "pending": {}}, False
    for n, ln in enumerate(open(path, encoding="utf-8"), 1):
        ln = ln.strip()
        if not ln or ln.startswith("#"):
            continue
        kind = ln.split(None, 1)[0]
        if kind == "listing-sha256":
            have_sha = True
            if ln.split()[1] != lst_sha:
                bad.append(f"manual notes {os.path.basename(path)}: listing hash {ln.split()[1][:16]}… ≠ "
                           f"{lst_sha[:16]}… — does not belong to this listing")
                return empty
            continue
        f = ln.split(None, 4 if kind == "store" else 3)
        if kind not in ("store", "call", "pending") or len(f) < (5 if kind == "store" else 4):
            bad.append(f"manual notes {os.path.basename(path)}:{n}: unintelligible line or no justification")
            continue
        try:
            a, w = int(f[1], 16), int(f[2], 16)
        except ValueError:
            bad.append(f"manual notes {os.path.basename(path)}:{n}: no address and instruction word")
            continue
        if words.get(a) != w:
            bad.append(f"manual notes {os.path.basename(path)}:{n}: at address {a:08x} the listing does not have {w:08x}")
            continue
        if kind == "store":
            notes["store"][a] = (int(f[3], 16), f[4])
        else:
            notes[kind][a] = f[3]
    if not have_sha:
        bad.append(f"manual notes {os.path.basename(path)}: no listing-sha256 line — not bound to the listing")
        return empty
    return notes


# ---- pins
def touched_pins(ea, width, v):
    port, kind, idx = P.decode_reg(ea & ~3)
    s, keep, one, unk, _ = v
    sh = (ea & 3) * 8
    wmask = (((1 << (width * 8)) - 1) << sh) & M32 if width < 4 else M32
    changed = (M32 & ~keep) if (s == (ea & ~3) and width == 4) else wmask
    out = []
    for pin, lo, w in P.fields(kind, idx):
        fm = ((1 << w) - 1) << lo
        if not (changed & fm):
            continue
        known = not (unk & fm) and not (keep & fm) and width == 4
        out.append((pin, ((one & fm) >> lo) if known else None))
    return port, kind, out


def judge(port, kind, pin, val_):
    key, name = (port, pin), f"P{port}{pin}"
    if kind == "INT":
        return f"{name}: write of a PIO interrupt register — the pin spec does not set it"
    if port == "?" or pin not in P.EXISTS.get(port, set()):
        return f"P{port}: {kind} field of pin {pin} — no such pin (DS-R11:2494-2592)"
    if kind == "DRV":
        return f"{name}: drive strength (DRV) — the pin spec does not set it"
    al = P.ALLOWED.get(key)
    if al is None:
        return f"{name}: {kind} — {P.WHY_FORBIDDEN.get(key, 'not in the pin spec table')}"
    if kind == "DAT":
        return None if al["dat"] else f"{name}: level — not allowed"
    allowed = al["cfg"] if kind == "CFG" else al["pul"]
    if allowed is P.ANY:
        return None
    if val_ is None:
        return f"{name}: {kind} — value not determined by the listing; allowed {sorted(allowed)}"
    if val_ not in allowed:
        return f"{name}: {kind} = {val_} — allowed {sorted(allowed) if allowed else 'do not touch'} ({al['why']})"
    return None


def fmt_val(v):
    s, k, o, u, _ = v
    if s is None and not u:
        return f"0x{o:08x}"
    parts = []
    if s is not None:
        parts.append(f"[0x{s:08x}] & 0x{k:08x}")
    if o:
        parts.append(f"| 0x{o:08x}")
    if u:
        parts.append(f"| ?(0x{u:08x})")
    return " ".join(parts)


CALLEE_SAVED = {A.ARM_REG_R4, A.ARM_REG_R5, A.ARM_REG_R6, A.ARM_REG_R7, A.ARM_REG_R8, A.ARM_REG_R9, A.ARM_REG_R10,
                A.ARM_REG_R11}


def clobbers(fns):
    """Registers a listing function may change (including through its calls). GCC with -fipa-ra relies on this for
    its own functions: a value in r0…r3/ip may survive a call if the callee does not touch them. r4…r11 saved by the
    first push/stmdb sp! and restored are not clobbered; a call outside the listing clobbers everything per AAPCS."""
    by_addr = {fn.addrs[0]: fn for fn in fns}
    own, calls = {}, {}
    for fn in fns:
        saved = set()
        for a in fn.addrs[:3]:
            i = fn.insns[a]
            if i.id == A.ARM_INS_PUSH or (i.id == A.ARM_INS_STMDB and i.operands[0].reg == A.ARM_REG_SP):
                saved = {o.reg for o in i.operands if o.type == A.ARM_OP_REG} & CALLEE_SAVED
                break
        w, cs = set(), set()
        for a in fn.addrs:
            i = fn.insns[a]
            _, wr = regs_rw(i)
            if wr is None:
                w |= set(CLOBBER) | CALLEE_SAVED
                continue
            w |= set(wr) - {A.ARM_REG_PC, A.ARM_REG_SP}
            if i.id in (A.ARM_INS_BL, A.ARM_INS_BLX, A.ARM_INS_B, A.ARM_INS_BX):
                t = i.operands[0].imm if i.operands and i.operands[0].type == A.ARM_OP_IMM else None
                if t is not None and fn.lo <= t < fn.hi and i.id == A.ARM_INS_B:
                    continue
                if i.id == A.ARM_INS_BX and i.operands[0].reg == A.ARM_REG_LR:
                    continue
                if t is not None and t in by_addr:
                    cs.add(t)
                else:
                    w |= set(CLOBBER)
        own[fn.addrs[0]] = (w - saved) | {A.ARM_REG_LR}
        calls[fn.addrs[0]] = cs
    res = dict(own)
    changed = True
    while changed:
        changed = False
        for f, cs in calls.items():
            new = res[f].union(*[res[c] for c in cs]) if cs else res[f]
            saved = own[f]
            if new != res[f]:
                res[f] = new
                changed = True
    # r4…r11 saved by the prologue are not clobbered through calls either
    for fn in fns:
        f = fn.addrs[0]
        i0 = [fn.insns[a] for a in fn.addrs[:3]]
        for i in i0:
            if i.id == A.ARM_INS_PUSH or (i.id == A.ARM_INS_STMDB and i.operands[0].reg == A.ARM_REG_SP):
                res[f] -= {o.reg for o in i.operands if o.type == A.ARM_OP_REG} & CALLEE_SAVED
                break
    return res


def analyze(funcs, words, notes, bad, image=None, code_sections=(".text",), kit_want=None):
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    md.detail = True
    fns = [fn for fn in (Fn(f, md, bad, f.get("section") in code_sections) for f in funcs) if fn.addrs]
    starts = {fn.addrs[0] for fn in fns}
    taken = {w & ~1 for w in words.values() if (w & ~1) in starts}
    clob = clobbers(fns)
    args, rets, ctx = {}, {}, None
    for _ in range(MAX_ROUNDS):
        ctx = Ctx(fns, words, args, rets, taken, image, clob)
        ctx.kit_want = kit_want or ctx.kit_want
        for fn in fns:
            a0 = fn.addrs[0]
            analyze_fn(ctx, fn, dict(zip(ARG_REGS, args[a0])) if a0 in args and a0 not in taken else {})
        new_args = {t: (v if t not in args else tuple(join(a, b) for a, b in zip(args[t], v)))
                    for t, v in ctx.new_args.items()}
        new_rets = {t: (v if t not in rets else tuple(join(a, b) for a, b in zip(rets[t], v)))
                    for t, v in ctx.new_rets.items()}
        new_taken = taken | ctx.new_taken
        if new_args == args and new_rets == rets and new_taken == taken:
            break
        args, rets, taken = new_args, new_rets, new_taken
    else:
        ctx.u(f"interprocedural analysis did not converge in {MAX_ROUNDS} rounds")

    for addrs, wh in ctx.fused:                           # table: nothing jumps to the instructions after cmp up to the table jump
        if any(a in ctx.targets for a in addrs):
            ctx.u(f"jump table: there is a jump to one of its instructions (bypassing cmp/bhi) — the bound and table address are not proven: {wh}")
    out = {"stores": [], "mismatches": [], "unresolved": list(ctx.unres), "ext_calls": [], "notes_used": []}
    total = sum(len(fn.addrs) for fn in fns)
    miss = {fn.name: [a for a in fn.addrs if a not in ctx.visited] for fn in fns}
    miss = {k: v for k, v in miss.items() if v}
    out["coverage"] = (total - sum(len(v) for v in miss.values()), total)
    for name, m in sorted(miss.items(), key=lambda x: -len(x[1])):
        out["unresolved"].append(f"unanalysed instructions: {len(m)} in {name} (first {m[0]:08x})")
    out["_insn"] = {a for fn in fns for a in fn.addrs}
    out["_starts"] = {fn.addrs[0] for fn in fns}
    out["_loaded"] = set(ctx.loaded_data)
    out["_tables"] = list(ctx.tables)
    out["_spans"] = set(ctx.load_spans)
    out["_pool"] = set(ctx.pool)
    out["_wide"] = set(ctx.wide)
    out["_flow"] = kit_data.Flow(fns, ctx.succ, ctx.kit_const, ctx.wide_at, ctx.wide_exact, regs_rw, cond)
    for a, (wh, kind, tgt) in sorted(ctx.ext_calls.items()):
        ok = notes["call"].get(a)
        out["ext_calls"].append({"where": wh, "kind": kind, "target": tgt, "allowed": ok,
                                 "pending": notes["pending"].get(a)})
        if a in notes["pending"]:
            out["unresolved"].append(f"call waiting for a decision: {wh} — {notes['pending'][a]}")
            out["notes_used"].append(a)
        elif ok is None:
            out["unresolved"].append(f"call \"{kind}\"{'' if tgt is None else f' 0x{tgt:08x}'} not resolved in the notes file: {wh}")
        else:
            out["notes_used"].append(a)
    for _, (wh, ea, width, v, iaddr) in sorted(ctx.stores.items()):
        note = None
        if iaddr in notes["store"]:
            mask, why = notes["store"][iaddr]
            if v[0] != (ea & ~3) or width != 4:
                out["unresolved"].append(f"manual notes {iaddr:08x}: applies only to a read-modify-write of the same register")
            else:
                v = (v[0], v[1] | (v[3] & mask), v[2], v[3] & ~mask, v[4])
                note = f"resolved manually: bits 0x{mask:08x} are written as read — {why}"
                out["notes_used"].append(iaddr)
        port, kind, pins = touched_pins(ea, width, v)
        out["stores"].append({"where": wh, "reg": f"0x{ea:08x}", "port": port, "kind": kind, "value": fmt_val(v),
                              "pins": [(f"P{port}{p}", x) for p, x in pins], "note": note})
        if width != 4:
            out["mismatches"].append({"where": wh, "msg": f"write of {width} bytes to a PIO register — fields are not analysed"})
        for p, x in pins:
            msg = judge(port, kind, p, x)
            if msg:
                out["mismatches"].append({"where": wh, "msg": msg})
    for a in sorted(set(notes["store"]) | set(notes["call"]) | set(notes["pending"])):
        if a not in out["notes_used"]:
            out["unresolved"].append(f"manual notes {a:08x} do not belong to any place (has the listing changed?)")
    return out


def image_layout(data):
    """Image header (tools/mkplugin.py: magic, version, load address, size, entry point, …) →
    (payload offset in the file, load address, size, entry point) or None."""
    if len(data) < 32:
        return None
    magic, ver, load, size, entry = struct.unpack_from("<5I", data)
    if magic != HDR_MAGIC or ver not in (1, 2):
        return None
    return (32 if ver == 1 else 64), load, size, entry


def _file_at(image, a, n):
    """n bytes of the checked file at address a; empty below the load address."""
    data, poff, load = image
    return data[poff + a - load:poff + a - load + n] if a >= load else b""


def check_bin(words, extra, data, out, fns_starts, kit_funcs=None):
    """P1-1: every payload byte of the image is covered by the listing (instruction, word, data dump or "..." over zeros) and
    matches the file; otherwise — "unresolved". kit_funcs — the listing's functions if the exception of kit_data.py may be used."""
    out["bin_sha256"] = hashlib.sha256(data).hexdigest()
    out["bin_match"] = False
    lay = image_layout(data)
    if lay is None:
        out["unresolved"].append("image header not recognised (a tools/mkplugin.py header was expected) — listing completeness cannot be checked")
        return
    poff, load, size, entry = lay
    out["image"] = {"payload_offset": poff, "load": load, "size": size, "entry": entry}
    if len(data) != poff + size:
        out["unresolved"].append(f"file length {len(data)} ≠ header {poff} + size {size}")
    cov = {}
    for a, w in words.items():
        for k, byte in enumerate(struct.pack("<I", w)):
            cov[a + k] = byte
    for a, byte in extra["bytes"].items():
        cov[a] = byte
    for a, ch in extra["ascii"].items():                 # byte only from the dump character column
        o = poff + (a - load)
        if a not in cov and 0 <= o < len(data):
            b_ = data[o]
            if (ch == "." and not 0x20 <= b_ < 0x7F) or (0x20 <= b_ < 0x7F and chr(b_) == ch):
                cov[a] = b_
    bad, outside = 0, 0
    for a, byte in cov.items():
        o = poff + (a - load)
        if not (load <= a < load + size) or o >= len(data):
            outside += 1
        elif data[o] != byte:
            bad += 1
    if outside:
        out["unresolved"].append(f"{outside} listing bytes outside the image payload (load address 0x{load:08x}, size {size})")
    if bad:
        out["unresolved"].append(f"{bad} bytes of the listing do not match the file")
    # uncovered bytes: objdump skips only zeros with "..." — these are allowed if the file has zeros there
    gap = set()
    covered_sorted = sorted(cov)
    import bisect
    for e in extra["elided"]:
        k = bisect.bisect_left(covered_sorted, e)
        lo = covered_sorted[k - 1] + 1 if k > 0 else load
        gap.update(range(lo, e))
    holes, start = [], None
    for a in range(load, load + size):
        o = poff + (a - load)
        ok = a in cov or (a in gap and o < len(data) and data[o] == 0)
        if not ok and start is None:
            start = a
        if ok and start is not None:
            holes.append((start, a))
            start = None
    if start is not None:
        holes.append((start, load + size))
    for h0, h1 in holes:
        out["unresolved"].append(f"image bytes 0x{h0:08x}…0x{h1 - 1:08x} ({h1 - h0} bytes) not covered by the listing — code or data without a check")
    out["bin_match"] = not bad and not outside and not holes
    out["bin_words_checked"] = len(words)
    out["bin_outside"] = (poff, len(data) - (poff + size))
    if (load + entry) not in fns_starts:
        out["unresolved"].append(f"entry point 0x{load + entry:08x} is not the start of a code function in the listing")
    # peripheral-area words anywhere in the file except instructions, resolved literals and tables
    insn, loaded, tables = out.pop("_insn", set()), out.pop("_loaded", set()), out.pop("_tables", [])
    spans = out.pop("_spans", set())
    known = insn | out.pop("_pool", set())                # glued window: only instructions and the literal pool (review M-2), not .rodata/.data
    hits = []
    for o in range(0, len(data) - 3):
        w = struct.unpack_from("<I", data, o)[0]
        if not PER_LO <= w < PER_HI:
            continue
        a = load + (o - poff)
        inside = o >= poff
        if inside and o % 4 == 0 and (a in insn or a in loaded):
            continue
        lo = a & ~3
        if inside and (a & 3) and lo in known and (lo + 4) in known \
                and not any(s_ < a + 4 and a < s_ + w_ for s_, w_ in spans):
            continue                                      # two adjacent words glued, each an instruction or a pool literal
            #   (return 2 of L4-S, No. 131; return 3 — only the pool in a code section), not a data word; a code load inside the window is a finding
        if inside and any(t <= a and a + 4 <= t + n for t, n in tables):
            continue                                      # inside a resolved jump table: these are its elements
        place = f"address {a:08x}" if inside else "header"
        hits.append((a, f"word 0x{w:08x} (peripheral region) in the file at offset 0x{o:x} ({place}) "
                        "not taken by an analysed load"))
    if kit_funcs is None:
        out["unresolved"] += [msg for _, msg in hits]
        return
    stay, out["exceptions"], out["kit_review"] = kit_data.apply(
        hits, kit_funcs, insn, lambda a, n: _file_at((data, poff, load), a, n), (load, size), loaded, spans,
        out["_wide"], out["_flow"], [e["target"] for e in out["ext_calls"]], out["bin_match"])
    out["unresolved"] += stay


def scan_sources(paths):
    rx = re.compile(r"0x0?1[cC]2(?:0[89aAbB][0-9a-fA-F]{2}|[0-9a-fA-F]?)\b|0x0?1[cC]20000\b|PIO_BASE|_CFG[0-3]\b|_PUL[01]?\b|_DAT\b")
    hits = []
    for p in paths:
        files = [p] if os.path.isfile(p) else [os.path.join(r, f) for r, _, fs in os.walk(p) for f in sorted(fs)
                                               if f.endswith((".c", ".h", ".S", ".s"))]
        for f in sorted(files):
            for n, ln in enumerate(open(f, encoding="utf-8", errors="replace"), 1):
                if rx.search(ln):
                    hits.append(f"{f}:{n}: {ln.strip()[:140]}")
    return hits


def fw_names(paths):
    names = {}
    rx = re.compile(r"#define\s+(\w+)\s+(?:\(\(.*?\))?\s*0x([0-9a-fA-F]{8})u?\b")
    for p in paths:
        for ln in open(p, encoding="utf-8", errors="replace"):
            m = rx.search(ln)
            if m:
                names.setdefault(int(m.group(2), 16), m.group(1))
    return names


def check_listing(lst, binpath, notes_path=None, sections_path=None, kit_data_ok=False):
    if not binpath:
        raise ListingError("--bin is required: the file going to the device is what is checked")
    lst_sha = hashlib.sha256(open(lst, "rb").read()).hexdigest()
    funcs, words, bad, extra = parse_listing(lst)
    notes = load_notes(notes_path, lst_sha, words, bad)
    data = open(binpath, "rb").read()
    lay = image_layout(data)
    image = (data, lay[0], lay[1]) if lay else None
    assumptions = list(ASSUMPTIONS)
    if sections_path:
        secs = parse_sections(sections_path)
        code = tuple(k for k, v in secs.items() if v[2])
        for name in extra["sections"]:
            if name not in secs:
                bad.append(f"listing section {name} is not in the section table")
    else:
        code = (".text",)
        assumptions.append("no section table: code is the .text section by name, the other listing sections are data")
    out = analyze(funcs, words, notes, bad, image, code, kit_data.wanted(funcs, lambda a, n: _file_at(image, a, n)) if kit_data_ok and image else None)
    out["unresolved"] = bad + out["unresolved"]
    out["listing_sha256"] = lst_sha
    out["code_sections"] = list(code)
    check_bin(words, extra, data, out, {fn_addr for fn_addr in out.pop("_starts", set())},
              funcs if kit_data_ok else None)
    if out.get("exceptions"):
        assumptions.append(kit_data.ASSUMPTION)
    for k in ("_insn", "_loaded", "_tables", "_spans", "_pool", "_wide", "_flow"):
        out.pop(k, None)
    out["not_checked"], out["assumptions"] = NOT_CHECKED, assumptions
    out["rc"] = 1 if out["mismatches"] or out["unresolved"] else 0
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("listing")
    ap.add_argument("--bin", required=True)
    ap.add_argument("--notes", help="manual notes file (store/call/pending lines, bound to the listing hash)")
    ap.add_argument("--sections", help="`objdump -h` output of the same ELF: which sections are code")
    ap.add_argument("--src", action="append", default=[])
    ap.add_argument("--fw-defs", action="append", default=[])
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    try:
        out = check_listing(a.listing, a.bin, a.notes, a.sections)
    except (ListingError, OSError) as e:
        print("REFUSED:", e)
        return 2
    if a.src:
        out["source_hits"] = scan_sources(a.src)
    names = fw_names(a.fw_defs) if a.fw_defs else {}
    if a.json:
        print(json.dumps(out, ensure_ascii=False, indent=1, default=str))
        return out["rc"]
    print(f"listing: {a.listing}  sha256 {out['listing_sha256']}")
    print(f"file:    {a.bin}  sha256 {out.get('bin_sha256')}  listing matches the file: {out.get('bin_match')}"
          f" (words {out.get('bin_words_checked')}; image: {out.get('image')}; code sections: {out.get('code_sections')})")
    c = out["coverage"]
    print(f"coverage: analysed {c[0]} of {c[1]} instructions")
    print(f"\nPort register write places (by the listing): {len(out['stores'])}")
    for s in out["stores"]:
        pins = ", ".join(f"{p}={'?' if v is None else v}" for p, v in s["pins"]) or "changes no pin"
        print(f"  {s['where']}\n      {s['reg']} P{s['port']}_{s['kind']} ← {s['value']}  :: {pins}")
        if s.get("note"):
            print(f"      {s['note']}")
    print(f"\nMismatches with the pin spec: {len(out['mismatches'])}")
    for m in out["mismatches"]:
        print(f"  {m['where']}: {m['msg']}")
    print(f"\nCalls outside the listing and indirect: {len(out['ext_calls'])}")
    for e in out["ext_calls"]:
        nm = names.get(e["target"], "") if e["target"] is not None else ""
        st = f"WAITING FOR A DECISION: {e['pending']}" if e.get("pending") else (f"allowed: {e['allowed']}" if e["allowed"] else "NOT ALLOWED")
        print(f"  {e['where']} [{e['kind']}{' ' + nm if nm else ''}] — {st}")
    print(f"\nUnresolved: {len(out['unresolved'])}")
    for u in out["unresolved"]:
        print("  " + u)
    if a.src:
        print(f"\nFrom the source (lines with PIO register addresses/names): {len(out['source_hits'])}")
        for h in out["source_hits"]:
            print("  " + h)
    print("\nNot checked by this tool:")
    for s in out["not_checked"]:
        print("  - " + s)
    print("Analysis assumptions:")
    for s in out["assumptions"]:
        print("  - " + s)
    print(f"\nTOTAL: mismatches {len(out['mismatches'])}, unresolved {len(out['unresolved'])}, coverage {c[0]}/{c[1]}")
    return out["rc"]


if __name__ == "__main__":
    sys.exit(main())
