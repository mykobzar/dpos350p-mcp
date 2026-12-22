#!/usr/bin/env python3
"""Builds the manual notes file for pincheck (L1-B, reviews B-3, S-5) from two sources:
  * notes/fw_reasons.txt — the general analysis of stock firmware functions (what they do with the pins), to which the
    fwcalls.py summary over dpos_named.c is added;
  * the file of places of a particular build (--manual): lines `store ADDRESS MASK justification` and
    `call ADDRESS justification` (indirect calls and places the listing analysis does not resolve by itself).
Each result line is bound to the address and the instruction word, the file — to the listing hash. A call without a
justification does not get into the file and stays "unresolved" for pincheck.

    python3 mknotes.py LISTING.lst --bin FILE.BIN [--sections SECTIONS.txt] [--manual PLACES.txt] -o NOTES.txt
A function with a fourth field "decision:" without a reference gives a `pending` line — pincheck refuses until there is a decision.
"""
import argparse, hashlib, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fwcalls  # noqa: E402
import pincheck  # noqa: E402


def load_reasons(path):
    r = {}
    for ln in open(path, encoding="utf-8"):
        ln = ln.strip()
        if not ln or ln.startswith("#"):
            continue
        f = [x.strip() for x in ln.split("|")]
        a, name, why = f[0], f[1], f[2]
        decision = None                                   # None — no decision needed; "" — needed, not made yet
        if len(f) > 3 and f[3].startswith("decision:"):
            decision = f[3][len("decision:"):].strip()
        r[int(a, 16)] = (name, why, decision)
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("listing")
    ap.add_argument("--bin", required=True)
    ap.add_argument("--manual")
    ap.add_argument("--sections")
    ap.add_argument("--reasons", default=os.path.join(HERE, "notes/fw_reasons.txt"))
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    sha = hashlib.sha256(open(a.listing, "rb").read()).hexdigest()
    _, words, _, _ = pincheck.parse_listing(a.listing)
    rep = pincheck.check_listing(a.listing, a.bin, None, a.sections)
    reasons = load_reasons(a.reasons)
    funcs, by_name = fwcalls.load(os.path.join(fwcalls.REPO, "dpos350p/dpos_named.c"))
    hl = fwcalls.helpers(funcs)
    manual_calls, manual_stores = {}, []
    if a.manual:
        for ln in open(a.manual, encoding="utf-8"):
            ln = ln.strip()
            if not ln or ln.startswith("#"):
                continue
            f = ln.split(None, 3 if ln.startswith("store") else 2)
            if f[0] == "call":
                manual_calls[int(f[1], 16)] = f[2]
            elif f[0] == "store":
                manual_stores.append((int(f[1], 16), f[2], f[3]))
    lines = [f"# Notes file for {os.path.basename(a.listing)} — built by mknotes.py; manual edits only through --manual",
             f"listing-sha256 {sha}"]
    left = []
    for e in rep["ext_calls"]:
        addr = int(e["where"].split("(")[1].split(":")[0], 16)
        tgt = e["target"]
        if addr in manual_calls:
            lines.append(f"call {addr:08x} {words[addr]:08x} {manual_calls[addr]}")
        elif tgt is not None and tgt in reasons:
            name, why, decision = reasons[tgt]
            c = fwcalls.closure(tgt, funcs, by_name, hl)
            auto = fwcalls.summary(c)
            if "no PIO constants" in why and (c["pio"] or c["via"] or c["indirect"]):
                left.append(f"{e['where']} — justification \"no PIO constants\" contradicts the analysis: {auto}")
                continue
            if decision == "":
                lines.append(f"pending {addr:08x} {words[addr]:08x} {name} 0x{tgt:08x}: {why} [auto: {auto}]")
                continue
            tail = f"; allowed by decision: {decision}" if decision else ""
            lines.append(f"call {addr:08x} {words[addr]:08x} {name} 0x{tgt:08x}: {why}{tail} [auto: {auto}]")
        else:
            left.append(e["where"])
    for addr, mask, why in manual_stores:
        lines.append(f"store {addr:08x} {words[addr]:08x} {mask} {why}")
    open(a.out, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print(f"call lines: {sum(1 for l in lines if l.startswith('call'))}, pending (waiting for a decision): "
          f"{sum(1 for l in lines if l.startswith('pending'))}, store: {len(manual_stores)}; without justification: {len(left)}")
    for w in left:
        print("  without justification:", w)
    return 0


if __name__ == "__main__":
    sys.exit(main())
