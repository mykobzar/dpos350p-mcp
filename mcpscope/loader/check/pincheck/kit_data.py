"""Exception of the pin check for the read-only data of the style kit. Valid for the image of that day (VALID_ON); a new build
needs a new review.

It clears one message of pincheck.check_bin, "word ... (peripheral region) in the file ...", and only for words that lie wholly
inside a symbol of LIST. Fonts and colour tables are bytes; some four neighbours read as 0x01Cxxxxx by chance. All other rules, and
all other words, are judged as before. Used by gate.py for a loader folder only; pincheck.py on its own does not use it.

Closed by default: any doubt refuses the whole entry, its words stay "unresolved" and the message says why. The address comes from
the listing of the checked build; name, length and SHA-256 of the bytes are fixed here.
"""
import datetime, hashlib, struct, zoneinfo
from collections import namedtuple

from capstone import arm as A

VALID_ON = datetime.date(2026, 12, 24)                    # this day only; not an argument, not a variable

Entry = namedtuple("Entry", "name length sha256 reason")
KIT_SYMBOLS = frozenset({"px_fn_font_text15", "px_fn_font_text17", "px_fn_font_text20", "fn_lin6", "fn_pair_mid"})
_FONT = "glyph pixels of the kit font, 4-bit tokens (const uint8_t[], read by bytes)"
_COLOUR = "colour table of the kit (const uint16_t[], read by half-words)"
LIST = (
    Entry("px_fn_font_text15", 4953, "af84cef9d4f333288330fb207f324997b73bc0f94f75316376371dc24a755009", _FONT),
    Entry("px_fn_font_text17", 6103, "3c1990862835bdc0286277f1835519c864f476a8be2406050c83cfd688e2f579", _FONT),
    Entry("px_fn_font_text20", 7322, "bec3c80177230c64bc8d4b046bb2671a68c370082c89777470b1b128f939916f", _FONT),
    Entry("fn_lin6", 128, "5ea4620397055201f5b254281684176ac72d0244655ea77cae274b710b15f3e0", _COLOUR),
    Entry("fn_pair_mid", 9016, "46b5dbe39156de2e4650aa667e8707c8268f9e42e21691c17f91ba08731eb408", _COLOUR),
)
ASSUMPTION = ("kit data exception: no code takes a 32-bit word of the listed symbols through a pointer read back from memory (a font "
              "structure, a stack slot): the reviewer of the build reads the loads listed under \"for review\"")

# What pincheck.analyze records for this file. fns: functions; succ: instruction → next ones; const: {(instruction, register,
# constant after it)}; wide_at: {load of 4 bytes or more: its address was unknown}; exact: {(load, register, its exact address)};
# regs_rw, cond: helpers of pincheck.
Flow = namedtuple("Flow", "fns succ const wide_at exact regs_rw cond")
_ARGS = (A.ARM_REG_R0, A.ARM_REG_R1, A.ARM_REG_R2, A.ARM_REG_R3)


def _data_ranges(funcs, image):
    """→ (ranges of the symbols of LIST by name, ranges of the data symbols that hold a pointer to them, also through one another)."""
    order = sorted(f["addr"] for f in funcs)
    kit = {(f["addr"], f["addr"] + e.length): e.name for e in LIST for f in funcs if f["name"] == e.name}
    data = []                                             # (start, end, words): objdump shows them as words or as a dump of bytes
    for f in funcs:
        if all(d for _, _, d in f["ins"]):
            b = image(f["addr"], next((a for a in order if a > f["addr"]), f["addr"] + 0x10000) - f["addr"])
            data.append((f["addr"], f["addr"] + len(b), struct.unpack(f"<{len(b) // 4}I", b[:len(b) // 4 * 4])))
    hold, n = set(), -1
    while n != len(hold):
        n = len(hold)
        to = list(kit) + list(hold)
        hold |= {(lo, hi) for lo, hi, ws in data if (lo, hi) not in hold and any(a <= w < b for w in ws for a, b in to)}
    return kit, hold


def wanted(funcs, image):
    """The constants pincheck.analyze has to record: pointers to the symbols (8 bytes before and the end included: loops with a
    pre-decremented or an end pointer), to the data that holds such pointers, to functions."""
    kit, hold = _data_ranges(funcs, image)
    rs, starts = [(lo - 8, hi + 1) for lo, hi in kit] + list(hold), {f["addr"] for f in funcs}
    return (lambda v: v in starts or any(lo <= v < hi for lo, hi in rs)) if kit else None


def _refs(flow, image):
    """→ {(instruction, register, constant it may hold after it)}: constants of the analysis, words taken from an exact address (a
    font structure) and, read from the instruction alone, address formation under a condition, which the analysis joins to
    "unknown": ldr rN, [pc, #…]; add/sub rN, pc, #…; every movt with every movw/mov of the same register in the function."""
    def word(a):
        b = image(a, 4)
        return struct.unpack("<I", b)[0] if len(b) == 4 else 0
    out = set(flow.const) | {(i, r, word(a)) for i, r, a in flow.exact}
    for fn in flow.fns:
        low = {}
        for i in fn.insns.values():
            if i.id in (A.ARM_INS_MOVW, A.ARM_INS_MOV) and i.operands[1].type == A.ARM_OP_IMM:
                low.setdefault(i.operands[0].reg, set()).add(i.operands[1].imm & 0xFFFF)
        for i in fn.insns.values():
            ops, pc = i.operands, i.address + 8
            if i.id == A.ARM_INS_MOVT:
                out |= {(i.address, ops[0].reg, ops[1].imm << 16 | v) for v in low.get(ops[0].reg, ())}
            elif i.id == A.ARM_INS_LDR and ops[1].type == A.ARM_OP_MEM and ops[1].mem.base == A.ARM_REG_PC and not ops[1].mem.index:
                out.add((i.address, ops[0].reg, word(pc + ops[1].mem.disp)))
            elif i.id in (A.ARM_INS_ADD, A.ARM_INS_SUB, A.ARM_INS_ADR) and ops[-1].type == A.ARM_OP_IMM \
                    and (i.id == A.ARM_INS_ADR or len(ops) == 3 and ops[1].type == A.ARM_OP_REG and ops[1].reg == A.ARM_REG_PC):
                out.add((i.address, ops[0].reg, pc - ops[-1].imm if i.id == A.ARM_INS_SUB else pc + ops[-1].imm))
    return out


def _derived_loads(flow, lo, hi, image):
    """Loads of 4 bytes or more whose base or index register is derived from the address of the symbol: any arithmetic, conditional
    or not, loops, arguments and results of direct calls. A pointer read back from memory is lost (see for_review)."""
    seed = {}
    for a, r, v in _refs(flow, image):
        if lo - 8 <= v <= hi:
            seed.setdefault(a, set()).add(r)
    by = {fn.addrs[0]: fn for fn in flow.fns}
    args, rets, found = {a: frozenset() for a in by}, set(), set()
    while True:
        before = (dict(args), set(rets))
        for start, fn in by.items():
            state, work = {start: args[start]}, [start]
            while work:
                a = work.pop()
                i, st = fn.insns[a], set(state[a])
                ops = i.operands
                rd, wr = flow.regs_rw(i)
                mems = [o.mem for o in ops if o.type == A.ARM_OP_MEM]
                call = i.id in (A.ARM_INS_BL, A.ARM_INS_BLX)
                tail = i.id == A.ARM_INS_B and ops[0].imm in by and not fn.lo <= ops[0].imm < fn.hi
                if call or tail:
                    t = ops[0].imm if ops[0].type == A.ARM_OP_IMM else None
                    if t in by:
                        args[t] |= st & set(_ARGS)
                    if call:
                        new = st - set(_ARGS) - {A.ARM_REG_R12, A.ARM_REG_LR}
                        if t in rets:
                            new.add(A.ARM_REG_R0)
                        st = new | st if flow.cond(i) else new
                    elif t in rets:
                        rets.add(start)
                else:
                    if a in flow.wide_at:
                        base = {r for m in mems for r in (m.base, m.index)} if mems else {ops[0].reg}
                        if base & st:
                            found.add(a)
                    load = i.mnemonic.startswith(("ld", "vld", "pop", "vpop", "swp"))
                    keep = {m.base for m in mems} if mems else {ops[0].reg} if load and ops and i.id != A.ARM_INS_POP else set()
                    src = set(rd or ()) & st
                    for r in wr or ():
                        if load and r not in keep:        # the value from memory
                            if not flow.cond(i):
                                st.discard(r)
                        elif src:
                            st.add(r)
                        elif not flow.cond(i):
                            st.discard(r)
                st |= seed.get(a, set())
                nxt = flow.succ.get(a, ())
                if not nxt and A.ARM_REG_R0 in st:
                    rets.add(start)
                for t in nxt:
                    if t not in state or not st <= state[t]:
                        state[t] = frozenset(st) | state.get(t, frozenset())
                        work.append(t)
        if (args, rets) == before:
            return found


def for_review(flow, funcs, image):
    """What the listing cannot decide: functions that take the address of a listed symbol or of data holding a pointer to one, and
    every function reachable from them (direct calls and function addresses) → [(name, takes, [loads of 4+ bytes through a pointer
    the analysis does not know])]."""
    kit, hold = _data_ranges(funcs, image)
    owner = {a: fn for fn in flow.fns for a in fn.addrs}
    by = {fn.addrs[0]: fn for fn in flow.fns}
    takes, edge = set(), {}
    for a, _, v in _refs(flow, image):
        if any(lo <= v < hi for lo, hi in list(kit) + list(hold)):
            takes.add(owner[a].addrs[0])
        if v in by:
            edge.setdefault(owner[a].addrs[0], set()).add(v)
    for start, fn in by.items():
        for i in fn.insns.values():
            if i.id in (A.ARM_INS_B, A.ARM_INS_BL, A.ARM_INS_BLX) and i.operands[0].type == A.ARM_OP_IMM and i.operands[0].imm in by:
                edge.setdefault(start, set()).add(i.operands[0].imm)
    seen, work = set(takes), list(takes)
    while work:
        for t in edge.get(work.pop(), ()):
            if t not in seen:
                seen.add(t)
                work.append(t)
    return [(by[s].name, s in takes, [a for a in by[s].addrs if flow.wide_at.get(a)]) for s in sorted(seen)]


def _today():
    """Local date by the system's time zone file; the TZ variable of the environment has no effect."""
    with open("/etc/localtime", "rb") as f:
        return datetime.datetime.now(zoneinfo.ZoneInfo.from_file(f)).date()


def _date_refusal():
    try:
        today = _today()
    except (OSError, ValueError) as e:
        return f"the local date is not known ({e})"
    return None if today == VALID_ON else f"valid on {VALID_ON} only, the local date is {today}"


def _refusal(e, addr, funcs, insn, image, load_size, loaded, spans, wide, flow, ext_targets, bin_match):
    """Why the entry does not apply to this build, or None. image(a, n) → n bytes of the checked file at address a."""
    why = _date_refusal()
    if why:
        return why
    if e.name not in KIT_SYMBOLS:
        return "the symbol is not one of the kit's fonts or colour tables"
    if not bin_match:
        return "the listing does not match the file"
    same = [f for f in funcs if f["name"] == e.name]
    if len(same) != 1:
        return f"{len(same)} symbols with this name in the listing"
    f, end = same[0], addr + e.length
    if f["section"] != ".text" or any(not d for _, _, d in f["ins"]) or not insn or addr <= max(insn):
        return "not in the read-only data after the code, or holds code"
    load, size = load_size
    nxt = min([g["addr"] for g in funcs if g["addr"] > addr], default=load + size)
    if not end <= nxt < end + 4 or any(image(end, nxt - end)):
        return f"the length in the listing is not {e.length}"
    b = image(addr, e.length)
    if len(b) != e.length or hashlib.sha256(b).hexdigest() != e.sha256:
        return "the bytes differ (SHA-256)"
    if any(t is not None and addr <= t < end for t in ext_targets):
        return "code jumps into the symbol"
    # loads: 4 bytes or more anywhere in the symbol; any width over a peripheral-region word of it
    for a, n in sorted(wide):
        if n and a < end and addr < a + n or not n and addr <= a < end:
            return f"an analysed load of 4 bytes or more at {a:08x} touches the symbol"
    for a, n in [(a, 4) for a in loaded] + list(spans):
        for o in range(max(a - 3, addr), min(a + n, end - 3)):
            if 0x01C00000 <= struct.unpack("<I", image(o, 4))[0] < 0x01D00000:
                return f"an analysed load at {a:08x} touches a peripheral-region word of the symbol"
    far = _derived_loads(flow, addr, end, image)
    if far:
        return "loads of 4 bytes or more through a pointer derived from the symbol: " + ", ".join(f"{a:08x}" for a in sorted(far))
    return None


def apply(hits, funcs, insn, image, load_size, loaded, spans, wide, flow, ext_targets, bin_match):
    """hits: [(address, message)] of peripheral-region words in the file → (messages that stay, exceptions used,
    list for the reviewer if any was used)."""
    at = [(e, f["addr"]) for e in LIST for f in funcs if f["name"] == e.name]
    refused, used, stay = {}, {}, []
    for a, msg in hits:
        over = [(e, s) for e, s in at if a < s + e.length and s < a + 4]
        if not over:
            stay.append(msg)
            continue
        e, s = over[0]
        if len(over) > 1 or not (s <= a and a + 4 <= s + e.length):
            stay.append(f"{msg}; kit data exception refused: the word crosses the edge of {e.name}")
            continue
        if (e, s) not in refused:
            refused[e, s] = _refusal(e, s, funcs, insn, image, load_size, loaded, spans, wide, flow, ext_targets, bin_match)
        if refused[e, s]:
            stay.append(f"{msg}; kit data exception refused for {e.name}: {refused[e, s]}")
        else:
            used.setdefault((e, s), []).append(a)
    return stay, [{"symbol": e.name, "address": s, "length": e.length, "sha256": e.sha256, "words": len(v), "reason": e.reason,
                   "valid_on": str(VALID_ON)} for (e, s), v in used.items()], for_review(flow, funcs, image) if used else []
