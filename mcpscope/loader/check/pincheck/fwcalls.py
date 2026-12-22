#!/usr/bin/env python3
"""Analysis of stock firmware calls from the decompilation `dpos350p/dpos_named.c` (L1-B, review B-3).

    python3 fwcalls.py ADDRESS… [--named dpos350p/dpos_named.c] [--json]

For each stock firmware function, builds the call closure from the decompilation text (headers `//==== name @ address`)
and lists in it: PIO accesses (constants 0x01C20800…0x01C20BFF, DS-R11:2955, including `DAT_01c20…`); calls of "helpers"
(functions that somewhere receive a PIO address as an argument — gpio_set/gpio_clr etc.) with a non-constant address; calls
through a pointer (the closure is then incomplete) and functions missing from the decompilation. This is the basis of the
`call` lines of the notes file for pincheck — confidence 🟡: decompilation, not code; indirect calls inside the stock code
are not expanded.
"""
import argparse, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "../../../.."))
HDR = re.compile(r"^//==== (\S+) @ ([0-9a-f]+) ")
CALL = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
HEX = re.compile(r"\b0x([0-9a-fA-F]+)\b")
DAT = re.compile(r"(?<![0-9A-Za-z])_*DAT_([0-9a-fA-F]{8})\b")   # and _DAT_01c20894
IND = re.compile(r"\(\*+\s*\(code\s*\*+\)|\(\*+\s*[A-Za-z_]\w*\)\s*\(")   # (*(code *)x)(…), (*pcVar1)(…)
CALLARGS = re.compile(r"\b([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*;")
KW = {"if", "while", "for", "switch", "return", "sizeof", "do"}


def load(named):
    funcs, cur, body = {}, None, []
    for ln in open(named, encoding="utf-8", errors="replace"):
        m = HDR.match(ln)
        if m:
            if cur:
                funcs[cur[1]] = (cur[0], "".join(body))
            cur, body = (m.group(1), int(m.group(2), 16)), []
            continue
        if cur:
            body.append(ln)
    if cur:
        funcs[cur[1]] = (cur[0], "".join(body))
    by_name = {}
    for a, (n, _) in funcs.items():
        by_name.setdefault(n, a)
        by_name.setdefault(f"FUN_{a:08x}", a)
    return funcs, by_name


def pio_hits(body):
    out = set()
    for m in HEX.finditer(body):
        v = int(m.group(1), 16)
        if 0x01C20800 <= v < 0x01C20C00:
            out.add(v)
    for m in DAT.finditer(body):
        v = int(m.group(1), 16)
        if 0x01C20800 <= v < 0x01C20C00:
            out.add(v)
    return out


def helpers(funcs):
    """Functions that are somewhere called with a PIO address among the arguments (gpio_set(0x1c20890, …) etc.)."""
    h = set()
    for _, (n, body) in funcs.items():
        for m in CALLARGS.finditer(body):
            if pio_hits(m.group(2)):
                h.add(m.group(1))
    return h


def closure(addr, funcs, by_name, helper=frozenset()):
    seen, todo, pio, ind, missing, via = set(), [addr], {}, [], [], {}
    while todo:
        a = todo.pop()
        if a in seen:
            continue
        seen.add(a)
        if a not in funcs:
            missing.append(a)
            continue
        name, body = funcs[a]
        h = pio_hits(body)
        if h:
            pio[name] = sorted(h)
        for m in CALLARGS.finditer(body):
            if m.group(1) in helper and not pio_hits(m.group(2)):
                via.setdefault(name, set()).add(f"{m.group(1)}({m.group(2).strip()[:60]})")
        if IND.search(body):
            ind.append(name)
        for m in CALL.finditer(body):
            t = m.group(1)
            if t in KW:
                continue
            b = by_name.get(t)
            if b is not None and b not in seen:
                todo.append(b)
    return {"root": funcs.get(addr, ("?", ""))[0], "n": len(seen), "pio": pio, "indirect": sorted(set(ind)),
            "missing": missing, "via": {k: sorted(v) for k, v in via.items()}}


def summary(c):
    s = f"dpos_named.c: {c['root']}, closure of {c['n']} functions"
    if c["pio"]:
        s += "; PIO: " + "; ".join(f"{k} {', '.join(hex(v) for v in vs)}" for k, vs in sorted(c["pio"].items()))
    else:
        s += "; no PIO constants"
    if c["via"]:
        s += "; PIO through a helper with a non-constant address: " + "; ".join(f"{k}: {', '.join(v)}" for k, v in sorted(c["via"].items()))
    if c["indirect"]:
        s += f"; calls through a pointer in {', '.join(c['indirect'][:5])}{'…' if len(c['indirect']) > 5 else ''} (not expanded)"
    if c["missing"]:
        s += f"; missing from the decompilation: {', '.join(hex(a) for a in c['missing'][:3])}"
    return " ".join(s.split())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("addr", nargs="+")
    ap.add_argument("--named", default=os.path.join(REPO, "dpos350p/dpos_named.c"))
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    funcs, by_name = load(a.named)
    hl = helpers(funcs)
    res = {x: closure(int(x, 16), funcs, by_name, hl) for x in a.addr}
    if a.json:
        print(json.dumps(res, ensure_ascii=False, indent=1))
    else:
        for x, c in res.items():
            print(x, summary(c))
    return 0


if __name__ == "__main__":
    sys.exit(main())
