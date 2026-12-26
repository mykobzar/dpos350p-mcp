"""Tests of the L1-B tools: the port E rules test (porte/) and the pin checking tool (pincheck/).

pytest -q mcpscope/loader/check/test_check.py --basetemp …   (does not access the device)

Some pincheck messages are kept word for word (tools/c1/app/check/gate_c1.py classifies them by text), so a few asserts below
match exact substrings.
"""
import os, struct, subprocess, sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "../../.."))
sys.path.insert(0, os.path.join(HERE, "porte"))
sys.path.insert(0, os.path.join(HERE, "pincheck"))
import run_targets  # noqa: E402

# BAD variant of the reference → (tag, substring that at least one line with this tag must contain)
BAD_CASES = {
    1: ("CONTENTION", "PE0"),            # like the current core: PE0…PE3 outputs with one write
    2: ("PE5", "step 1(a)"),             # (a) not as the first write
    3: ("FALSEWR", ""),                  # (d) before (c): false write
    4: ("FALSEWR", ""),                  # (c)→(d) 4 us: PE0 rises while PE2 may still be 1
    5: ("PE5", "step 2"),                # PE1 output before writing 0
    6: ("CONTENTION", "P-E3/P-E5"),      # step 3: 2 us delay
    7: ("PE5", "PE1 reads back 1"),      # step 3: PE1 is not read back
    8: ("PE5", "step 4"),                # outputs before the idle levels
    9: ("PE22_24", "PE22"),              # port data written as a constant
    10: ("PE22_24", "PE22"),
    11: ("PE22_24", "PE24"),
    12: ("FORBIDDEN_PIN", "PE6"),
    13: ("OTHER_PORT", "PB"),
    14: ("DRV", ""),
    15: ("PE22_24", "PE24"),
    16: ("STROBE", "low"),
    17: ("PE1", ""),                     # D outputs before PE2 = 1
    18: ("CONTENTION", "P-E2"),          # without the 1 us delay
    19: ("A11", ""),
    20: ("CONTENTION", ""),              # reversed: PE2 = 0 before "D inputs"
    21: ("ADDR2", ""),
    22: ("PE4", ""),
    23: ("PE3a", ""),
    24: ("CONTENTION", "P-E3/P-E5"),     # leaving data output: 2 us instead of 5
    25: ("PE4", "PE0 is not output"),    # handover: PE0/2/3 inputs without pulls (review S-1, MY=2)
    26: ("PE4", "PE2/PE3"),              # handover with PE2 = 1 (review S-1, MY=3)
}


def test_reference_passes():
    r = run_targets.run("ref", 0, REPO)
    assert r["rc"] == 0, r.get("build_error") or [l for l in r["out"] if l.startswith("VIOL")][:10]
    assert not any(k.startswith("VIOL") for k in r["tags"])


@pytest.mark.parametrize("bad", sorted(BAD_CASES))
def test_bad_variant_caught(bad):
    tag, sub = BAD_CASES[bad]
    r = run_targets.run("ref", bad, REPO)
    assert r["rc"] == 1, r.get("build_error")
    hits = [l for l in r["out"] if l.startswith("VIOL " + tag + " ") and sub in l]
    assert hits, (bad, r["tags"])


def test_fw_core_shows_pe5_violation():
    """Calibration per the pin spec: on the current core, in the scenario "state unknown, PE1 released", the test must show a P-E5 violation."""
    r = run_targets.run("fw_core", 0, REPO)
    assert r["rc"] == 1
    reset = [l for l in r["out"] if "after reset" in l and l.startswith("VIOL")]
    assert any(" PE5 " in l for l in reset)
    assert any(" CONTENTION " in l and "PE0" in l for l in reset)


def test_r7j_has_no_first_access():
    r = run_targets.run("r7j", 0, REPO)
    assert r["rc"] == 1
    assert any("the target has no first access" in l for l in r["out"])


# ---- pin checking tool (revision 2: the gate is closed by default; fragments — from the L1-B review)
import pincheck  # noqa: E402
import armenc as E  # noqa: E402
from armenc import MOV, LDRLIT, BL, B, BXLR, BASE  # noqa: E402

# the r7j listing is built by gate.py from the rebuilt ELF (P1-1, P1-4): .text with -d and .data with -D, the section table
GR7 = os.path.join(REPO, "mcpscope/ref/l1/b/gate_r7j")
R7J_LST = os.path.join(GR7, "listing.lst")
R7J_SEC = os.path.join(GR7, "sections.txt")
R7J_BIN = os.path.join(REPO, "patch/build/DPOSMCP-launcher8-r7j.BIN")
R7J_NOTES = os.path.join(HERE, "pincheck/notes/r7j.txt")
GL1 = os.path.join(REPO, "mcpscope/ref/l1/b/gate_l1a_3b4f5b3a")
L1_NOTES = os.path.join(HERE, "pincheck/notes/l1a_3b4f5b3a.txt")
I = E.imm12

_put = [LDRLIT(4, 0, 6), 0xE59430A0, 0xE3C33CFF, 0xE1833401, 0xE58430A0, BXLR, ("d", 0x01C20800)]
_caller = [MOV(1, 5), BL(BASE + 28 + 4, BASE), 0xE24F0000 | I(BASE + 28 + 8 + 8 - BASE), 0xE5961000, 0xE12FFF30, BXLR]
CASES = [  # (name, functions) — each must give code 1
    ("STM to PE_CFG0/1", [("f", [LDRLIT(4, 0, 5), MOV(0, 0x01000000), MOV(1, 0), 0xE8840003, BXLR, ("d", 0x01C20890)])]),
    ("base + unknown register", [("f", [LDRLIT(3, 0, 5), 0xE0833002, MOV(0, 0x400000), 0xE58300A0, BXLR, ("d", 0x01C20800)])]),
    ("base from a function return", [("getbase", [LDRLIT(0, 0, 2), BXLR, ("d", 0x01C20890)]),
                                  ("f", [BL(BASE + 12, BASE), MOV(1, 0x01000000), 0xE5801000, BXLR])]),
    ("STRD: second word PE_CFG2", [("f", [LDRLIT(4, 0, 5), MOV(0, 0), MOV(1, 0x01000000), 0xE1C409F4, BXLR, ("d", 0x01C20800)])]),
    ("index with shift", [("f", [LDRLIT(4, 0, 5), MOV(5, 0x224), MOV(0, 0x01000000), 0xE7840105, BXLR, ("d", 0x01C20000)])]),
    ("negative offset", [("f", [LDRLIT(4, 0, 4), MOV(0, 0x400000), 0xE5040010, BXLR, ("d", 0x01C208B0)])]),
    ("loop with post-increment", [("f", [LDRLIT(4, 0, 7), MOV(0, 0), MOV(2, 2), 0xE4840004, 0xE2522001,
                                        B(1, BASE + 20, BASE + 12), BXLR, ("d", 0x01C20894)])]),
    ("VSTR to PIO", [("f", [LDRLIT(4, 0, 3), 0xED840B04, BXLR, ("d", 0x01C20890)])]),
    ("ldr pc, [pc, r0, lsl #2]", [("f", [0xE79FF100, BXLR, ("d", BASE + 12), LDRLIT(4, 3, 7), MOV(3, 0x400000),
                                          0xE58430A0, BXLR, ("d", 0x01C20800)])]),
    ("base from a table in the listing", [("f", [LDRLIT(3, 0, 5), 0xE5934000, MOV(0, 0x400000), 0xE58400A0, BXLR,
                                           ("d", BASE + 24), ("d", 0x01C20800)])]),
    ("bl FW_FPGA_POWER_OFF", [("f", [BL(BASE, 0x4004A1B4), BXLR])]),
    ("put(b) directly and indirectly (adr + blx)", [("put", _put), ("f", _caller)]),
    ("ldr r3, =FW; blx r3", [("f", [LDRLIT(3, 0, 3), 0xE12FFF33, BXLR, ("d", 0x4004A1B4)])]),
    ("one write with post-increment", [("f", [LDRLIT(4, 0, 4), MOV(0, 0), 0xE4840004, BXLR, ("d", 0x01C20898)])]),
    ("PIO base onto the stack (push after load)", [("f", [LDRLIT(4, 0, 3), 0xE92D0010, BXLR, ("d", 0x01C20800)])]),
]


@pytest.mark.parametrize("name,funcs", CASES, ids=[c[0] for c in CASES])
def test_pincheck_refuses(name, funcs, tmp_path):
    lst, b = E.build(funcs, str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1, (name, out["mismatches"], out["unresolved"])


def test_pincheck_clean_fragment_passes(tmp_path):
    """D = 0 by read-modify-write of PE_DAT — allowed, fully resolved."""
    lst, b = E.build([("f", [LDRLIT(4, 0, 5), 0xE59430A0, 0xE3C33CFF, 0xE58430A0, BXLR, ("d", 0x01C20800)])],
                     str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], (out["mismatches"], out["unresolved"])


def test_pincheck_thumb_and_bad_lines_refused(tmp_path):
    lst = tmp_path / "t.lst"
    lst.write_text("43100000 <tf>:\n43100000:\t4b01      \tldr\tr3, [pc, #4]\n43100002:\t601a      \tstr\tr2, [r3, #0]\n"
                   "43100004:\te12fff1e \tbx\tlr\nsomething unintelligible\n")
    b = tmp_path / "t.bin"
    b.write_bytes(bytes(0x20) + bytes.fromhex("014b1a60") + bytes.fromhex("1eff2fe1"))
    out = pincheck.check_listing(str(lst), str(b))
    assert out["rc"] == 1 and any("Thumb" in u for u in out["unresolved"]) and any("not parsed" in u for u in out["unresolved"])


def test_pincheck_low_addresses_and_bin_required(tmp_path):
    lst = tmp_path / "t.lst"
    lst.write_text("Disassembly of section .text:\n\n00008000 <f>:\n    8000:\te59f4004 \tldr\tr4, [pc, #4]\n"
                   "    8004:\te5840898 \tstr\tr0, [r4, #2200]\n    8008:\te12fff1e \tbx\tlr\n    800c:\t01c20000 \t.word\t0x01c20000\n")
    b = tmp_path / "t.bin"
    pay = struct.pack("<4I", 0xE59F4004, 0xE5840898, 0xE12FFF1E, 0x01C20000)
    b.write_bytes(struct.pack("<8I", 0x50434D44, 1, 0x8000, len(pay), 0, 0, 0, 0) + pay)
    out = pincheck.check_listing(str(lst), str(b))
    assert out["rc"] == 1 and out["stores"]                   # PE_CFG2 = ? → PE22
    with pytest.raises(pincheck.ListingError):
        pincheck.check_listing(str(lst), None)


def test_pincheck_r7j_closed_by_default():
    out = pincheck.check_listing(R7J_LST, R7J_BIN, None, R7J_SEC)   # without a notes file: calls and c4_put — refusal
    assert out["rc"] == 1
    assert sum(1 for u in out["unresolved"] if "not resolved" in u) == 110
    assert out["coverage"][0] == out["coverage"][1]


def test_pincheck_r7j_with_notes():
    out = pincheck.check_listing(R7J_LST, R7J_BIN, R7J_NOTES, R7J_SEC)
    assert out["rc"] == 0, (out["mismatches"], out["unresolved"])
    assert out["bin_match"] is True and len(out["stores"]) == 9 and all(s["port"] == "E" for s in out["stores"])


def test_pincheck_notes_bound_to_listing(tmp_path):
    """S-5: a notes file with another listing hash or with an instruction word of the wrong address — refusal."""
    bad = tmp_path / "n.txt"
    txt = open(R7J_NOTES, encoding="utf-8").read()
    bad.write_text(txt.replace("listing-sha256 ", "listing-sha256 0", 1))
    assert pincheck.check_listing(R7J_LST, R7J_BIN, str(bad), R7J_SEC)["rc"] == 1
    lines = [l for l in txt.splitlines() if l.startswith("store ")]
    w = lines[0].split()[2]
    bad.write_text(txt.replace(lines[0], lines[0].replace(w, "e1a00000", 1)))
    out = pincheck.check_listing(R7J_LST, R7J_BIN, str(bad), R7J_SEC)
    assert out["rc"] == 1 and any("the listing does not have" in u for u in out["unresolved"])


def test_pincheck_cli_codes(tmp_path):
    cmd = [sys.executable, os.path.join(HERE, "pincheck/pincheck.py"), R7J_LST]
    assert subprocess.run(cmd, capture_output=True).returncode != 0           # without --bin
    assert subprocess.run(cmd + ["--bin", R7J_BIN, "--notes", R7J_NOTES, "--sections", R7J_SEC], capture_output=True).returncode == 0
    assert subprocess.run(cmd + ["--bin", R7J_BIN, "--sections", R7J_SEC], capture_output=True).returncode == 1


# ---- repeated review: P1-1 listing completeness, P1-3 return, P1-5 self-modification, P1-2 decision on a call, P1-4 gate
G = [0xE30038A0, 0xE34031C2, MOV(0, 0x400000), 0xE5830000, BXLR]   # movw/movt r3 = PE_DAT; PE22 = 1 — without a literal


@pytest.mark.parametrize("funcs,drop", [
    ([("f", [MOV(0, 0), BXLR]), ("g", G)], 1),                                  # struck out at the end
    ([("f1", [MOV(0, 0), BXLR]), ("g", G), ("f2", [MOV(0, 0), BXLR])], 1),      # in the middle
    ([("g", G), ("f", [MOV(0, 0), BXLR])], 0),                                  # at the start (where the entry point is)
], ids=["end", "middle", "start"])
def test_pincheck_listing_hole_refused(funcs, drop, tmp_path):
    lst, b = E.build(funcs, str(tmp_path), drop=drop)
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("not covered by the listing" in u for u in out["unresolved"]), out["unresolved"]


def test_pincheck_real_listing_truncated(tmp_path):
    """plugin_init struck out of the listing of the real build 3b4f5b3a — refusal."""
    src = open(os.path.join(GL1, "listing.lst"), encoding="utf-8").read().split("\n\n")
    kept = [blk for blk in src if "<plugin_init>:" not in blk]
    assert len(kept) == len(src) - 1
    lst = tmp_path / "trunc.lst"
    lst.write_text("\n\n".join(kept))
    out = pincheck.check_listing(str(lst), os.path.join(GL1, "DPOSMCP.BIN"), None, os.path.join(GL1, "sections.txt"))
    assert out["rc"] == 1 and any("not covered by the listing" in u for u in out["unresolved"])
    assert any("entry point" in u for u in out["unresolved"])


def test_pincheck_listing_without_data_section_refused():
    """The r7j build listing (`objdump -d`, without .data) does not cover the image .data — refusal."""
    out = pincheck.check_listing(os.path.join(REPO, "patch/build/launcher8-r7j.lst"), R7J_BIN)
    assert out["rc"] == 1 and any("not covered by the listing" in u for u in out["unresolved"])


@pytest.mark.parametrize("name,funcs", [
    ("ldr lr, =FW; bx lr", [("f", [LDRLIT(14, 0, 2), BXLR, ("d", 0x4004A1B4)])]),
    ("mov lr, r0; bx lr", [("f", [0xE1A0E000, BXLR])]),
    ("ldr lr, =g; bx lr", [("f", [LDRLIT(14, 0, 2), BXLR, ("d", BASE + 12)]), ("g", G)]),
    ("pop {pc} without a saved lr", [("f", [0xE49DF004])]),
    ("self-modification: str into own instruction", [("f", [LDRLIT(3, 0, 4), LDRLIT(0, 1, 5), 0xE5830000, BXLR, ("d", BASE),
                                                  ("d", 0xE5830000)])]),
], ids=lambda x: x if isinstance(x, str) else "")
def test_pincheck_return_and_selfmod_refused(name, funcs, tmp_path):
    lst, b = E.build(funcs, str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1, (name, out["unresolved"])


def test_pincheck_decision_field(tmp_path):
    """P1-2: a call of the stock bus functions without a decision — `pending` → refusal; with a decision — one `call` line."""
    txt = open(L1_NOTES, encoding="utf-8").read()
    lines = [l for l in txt.splitlines() if l.startswith("call ") and "fpga_read_charge_flag" in l]
    assert lines and all("allowed by decision: accepted 2026-11-26 (output contention on D in the stock FPGA-bus functions)" in l
                         for l in lines)
    lst, b, sec = os.path.join(GL1, "listing.lst"), os.path.join(GL1, "DPOSMCP.BIN"), os.path.join(GL1, "sections.txt")
    assert pincheck.check_listing(lst, b, L1_NOTES, sec)["rc"] == 0
    bad = tmp_path / "n.txt"
    bad.write_text(txt.replace(lines[0], "pending" + lines[0][4:].split("; allowed by decision")[0], 1))
    out = pincheck.check_listing(lst, b, str(bad), sec)
    assert out["rc"] == 1 and any("waiting for a decision" in u for u in out["unresolved"])


def test_mknotes_pending_without_decision(tmp_path):
    reasons = tmp_path / "r.txt"
    src = open(os.path.join(HERE, "pincheck/notes/fw_reasons.txt"), encoding="utf-8").read()
    reasons.write_text("\n".join(l.split("| decision:")[0] + "| decision:" if "decision: accepted" in l
                                 else l for l in src.splitlines()) + "\n")
    out = tmp_path / "n.txt"
    r = subprocess.run([sys.executable, os.path.join(HERE, "pincheck/mknotes.py"), os.path.join(GL1, "listing.lst"),
                        "--bin", os.path.join(GL1, "DPOSMCP.BIN"), "--sections", os.path.join(GL1, "sections.txt"),
                        "--reasons", str(reasons), "-o", str(out)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert sum(1 for l in open(out, encoding="utf-8") if l.startswith("pending ")) == 3


def test_gate_refuses_without_rebuild(tmp_path, monkeypatch):
    """P1-4: no gate without a rebuild (a folder without build.sh — nothing to rebuild → code 2); gate accepts no manifest from outside."""
    import gate
    assert gate.main(["check", "--loader-dir", str(tmp_path), "--bin", R7J_BIN, "--notes", R7J_NOTES,
                      "--out", str(tmp_path / "o")]) == 2
    with pytest.raises(SystemExit):
        gate.main(["check", "--loader-dir", str(tmp_path), "--bin", R7J_BIN, "--notes", R7J_NOTES,
                   "--out", str(tmp_path / "o"), "--manifest", "m.txt"])
    with pytest.raises(SystemExit):              # rebuild only here: there is no parameter for another machine
        gate.main(["check", "--loader-dir", str(tmp_path), "--bin", R7J_BIN, "--notes", R7J_NOTES,
                   "--out", str(tmp_path / "o"), "--remote", "false"])


def test_gate_refuses_mismatching_image(tmp_path, monkeypatch):
    """P1-4: the rebuilt image does not match the checked one → code 1, before the checks. The build is substituted: the toolchain
    objdump is replaced by a stub, build.sh puts ready L1-A loader files (image 3b4f5b3a ≠ r7j)."""
    import gate, armtc
    fake = tmp_path / "tc"
    fake.mkdir()
    (fake / "arm-none-eabi-objdump").write_text("#!/bin/sh\necho stub\n")
    (fake / "arm-none-eabi-objdump").chmod(0o755)
    monkeypatch.setattr(armtc, "TC", str(fake / "arm-none-eabi-"))
    (tmp_path / "ld" / "src").mkdir(parents=True)
    (tmp_path / "ld" / "build.sh").write_text(f'mkdir -p "$1" && cp {GL1}/loader.bin {GL1}/loader.syms "$1/" && : > "$1/loader.elf"\n')
    assert gate.main(["check", "--loader-dir", str(tmp_path / "ld"), "--bin", R7J_BIN, "--notes", R7J_NOTES,
                      "--out", str(tmp_path / "o")]) == 1


def test_pincheck_fall_off_end_refused(tmp_path):
    """P2-1: f puts the PE_DAT base into r4 and falls through into label g, which writes PE_DAT — refusal."""
    lst, b = E.build([("pad", [MOV(0, 0), BXLR]), ("f", [LDRLIT(4, 2, 6), MOV(0, 0x400000)]),
                      ("g", [0xE5840000, BXLR, ("d", 0x01C208A0)])], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("falls through from the end of function f" in u for u in out["unresolved"]), out["unresolved"]


# ---- new loader L1-A: the L1-A working copy (or the repository after the merge); the notes file — by the listing hash
L1A_CANDIDATES = [os.path.join(REPO, "mcpscope"), os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/L1/a/mcpscope')]
L1A = next((p for p in L1A_CANDIDATES if os.path.exists(os.path.join(p, "loader/src/pe_bus.c"))), None)


@pytest.mark.skipif(L1A is None, reason="no L1-A code")
def test_l1a_porte_no_violations():
    r = run_targets.run("l1a", 0, REPO, os.path.join(L1A, "loader"))
    assert r["rc"] == 0, r.get("build_error") or [l for l in r["out"] if l.startswith("VIOL")][:10]


def test_l1a_pincheck_clean():
    """L1-A 3b4f5b3a: listing from the gate.py rebuild, the notes file — with the decision on the stock bus."""
    out = pincheck.check_listing(os.path.join(GL1, "listing.lst"), os.path.join(GL1, "DPOSMCP.BIN"), L1_NOTES,
                                 os.path.join(GL1, "sections.txt"))
    assert out["rc"] == 0 and out["bin_match"] is True, (out["mismatches"], out["unresolved"])
    assert all(s["port"] == "E" and s["where"].startswith("pe_") for s in out["stores"]) and len(out["stores"]) == 18


# ---- return 2 of L4-S (finding No. 131): form B jump table and a glued window of two resolved literals
NOP = 0xE320F000
CMP_R2_2, ADD_R3_R3_R2, LDRH_R3_R3_R2, ADD_PC_R3 = 0xE3520002, 0xE0833002, 0xE19330B2, 0xE08FF103


def _switch_b(head, case2=None, data=()):
    """f: ldr r3, =table; head(1, i_def) — two instructions (usually cmp r2, #2; bhi default); add r3, r3, r2;
    ldrh r3, [r3, r2]; add pc, pc, r3, lsl #2; nop; branches 0, 1, 2 (indices 7, 9, 11; case2(11, i_data) — words of branch 2);
    default (mov r0, #9; bx lr); data words; halfword table (0, 2, 4); literal with the table address."""
    c2 = case2(11, 0) if case2 else [MOV(0, 3), BXLR]
    i_def = 11 + len(c2)
    i_data = i_def + 2
    i_tab = i_data + len(data)
    i_lit = i_tab + 2
    if case2:
        c2 = case2(11, i_data)
    ws = [LDRLIT(3, 0, i_lit)] + head(1, i_def) + [ADD_R3_R3_R2, LDRH_R3_R3_R2, ADD_PC_R3, NOP, MOV(0, 1), BXLR,
                                                    MOV(0, 2), BXLR] + c2 + [MOV(0, 9), BXLR]
    ws += [("d", x) for x in data] + [("d", 0 | 2 << 16), ("d", 4), ("d", BASE + 4 * i_tab)]
    return ws


def _bhi(i_head, i_def):
    return [CMP_R2_2, B(8, BASE + 4 * (i_head + 1), BASE + 4 * i_def)]


def test_pincheck_jump_table_form_b_resolved(tmp_path):
    """GCC 14 form `cmp; bhi; add rT, rT, rJ; ldrh r, [rT, rJ]; add pc` — resolved: all branches visited, the table is from the file.
    On the old pincheck (before return 2) — "jump table without a bound" and unvisited branches."""
    lst, b = E.build([("f", _switch_b(_bhi))], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], out["unresolved"]


@pytest.mark.parametrize("name,head", [
    ("no bound (no cmp and bhi)", lambda ih, idf: [NOP, NOP]),
    ("cmp without bhi", lambda ih, idf: [NOP, CMP_R2_2]),
    ("cmp without bhi, nop instead of bhi", lambda ih, idf: [CMP_R2_2, NOP]),
    ("bhi without cmp of the same register", lambda ih, idf: [0xE3530002, B(8, BASE + 4 * (ih + 1), BASE + 4 * idf)]),   # cmp r3, #2
    ("signed bound (bgt)", lambda ih, idf: [CMP_R2_2, B(0xC, BASE + 4 * (ih + 1), BASE + 4 * idf)]),
], ids=lambda x: x if isinstance(x, str) else "")
def test_pincheck_jump_table_form_b_without_bound_refused(name, head, tmp_path):
    lst, b = E.build([("f", _switch_b(head))], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), (name, out["unresolved"])


def test_pincheck_jump_table_form_b_target_checked(tmp_path):
    """Branch 2 of a form B table writes PE_CFG2 with an unknown value (PE22) — mismatch: the table targets are analysed as for the old form."""
    ws = _switch_b(_bhi, lambda i, idata: [LDRLIT(4, i, idata), 0xE5840898, BXLR], data=(0x01C20000,))
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and out["coverage"][0] == out["coverage"][1], out["unresolved"]
    assert any("PE22" in m["msg"] for m in out["mismatches"]), out["mismatches"]
    assert not any("without a bound" in u for u in out["unresolved"])


def test_pincheck_jump_table_form_b_entered_from_elsewhere_refused(tmp_path):
    """A jump straight to the ldrh of a form B table (rT is different there) — the table address is not proven: "unresolved"."""
    ws = _switch_b(_bhi)
    k = ws.index(MOV(0, 9))
    ws[k] = B(0xE, BASE + 4 * k, BASE + 4 * 4)                           # default: b to ldrh
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("there is a jump to one of its instructions" in u for u in out["unresolved"]), out["unresolved"]


def test_pincheck_glued_literals_resolved(tmp_path):
    """An unaligned window from the tail of one resolved literal and the start of another (0x43110186, 0x431101c7 → 0x01c74311 at
    address +2, as in build c4b39bbd…) — not a data word. On the old pincheck — "word 0x01c74311 … not taken"."""
    lst, b = E.build([("f", [LDRLIT(0, 0, 3), LDRLIT(1, 1, 4), BXLR, ("d", 0x43110186), ("d", 0x431101C7)])], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 0, out["unresolved"]


@pytest.mark.parametrize("name,ws", [
    ("second word not taken by a load", [LDRLIT(0, 0, 2), BXLR, ("d", 0x43110186), ("d", 0x431101C7)]),
    ("first word not taken by a load", [LDRLIT(1, 0, 3), BXLR, ("d", 0x43110186), ("d", 0x431101C7)]),
    ("code reads the window with an unaligned load", [LDRLIT(0, 0, 4), LDRLIT(1, 1, 5), 0xE59F2002, BXLR,
                                                 ("d", 0x43110186), ("d", 0x431101C7)]),   # ldr r2, [pc, #2] = window +2
    ("code reads a halfword inside the window", [LDRLIT(0, 0, 4), LDRLIT(1, 1, 5), 0xE1DF20B3, BXLR,
                                          ("d", 0x43110186), ("d", 0x431101C7)]),          # ldrh r2, [pc, #3] → window +3
], ids=lambda x: x if isinstance(x, str) else "")
def test_pincheck_glued_literals_real_access_refused(name, ws, tmp_path):
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("0x01c74311" in u for u in out["unresolved"]), (name, out["unresolved"])


def test_pincheck_literal_next_to_pio_base_still_checked(tmp_path):
    """A literal next to a real PIO base: PE_CFG2 written with an unknown value (PE22) — mismatch, as before."""
    lst, b = E.build([("f", [LDRLIT(0, 0, 4), LDRLIT(1, 1, 5), 0xE5810898, BXLR, ("d", 0x43110186), ("d", 0x01C20000)])],
                     str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("PE22" in m["msg"] for m in out["mismatches"]), (out["mismatches"], out["unresolved"])


def test_pincheck_unloaded_pio_word_beside_literal_refused(tmp_path):
    """An aligned peripheral word in the pool, not taken by a load, next to a resolved literal — "unresolved", as before."""
    lst, b = E.build([("f", [LDRLIT(0, 0, 2), BXLR, ("d", 0x43110186), ("d", 0x01C20800)])], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("0x01c20800" in u for u in out["unresolved"]), out["unresolved"]


GL4 = os.path.join(REPO, "mcpscope/ref/l4/int")


@pytest.mark.skipif(not os.path.exists(os.path.join(GL4, "gate_listing.lst")), reason="no final L4 build")
def test_l4int_form_b_table_and_glued_literals_real():
    """Final L4 build (return 2, es_dispatch inlined into proto_cmd without a workaround): the listing has a form B table and
    an unaligned peripheral window from two literals; the gate passes thanks to fix No. 131 (old pincheck: 3 "unresolved")."""
    lst = os.path.join(GL4, "gate_listing.lst")
    txt = open(lst, encoding="utf-8").read()
    import re
    assert re.search(r"cmp\tr2, #9\n.*\tbhi\t.*\n.*\tadd\tr3, r3, r2\n.*\tldrh\tr3, \[r3, r2\]\n.*\tadd\tpc, pc, r3, lsl #2", txt)
    data = open(os.path.join(GL4, "DPOSMCP.BIN"), "rb").read()
    lay = pincheck.image_layout(data)
    glued = [lay[1] + o - lay[0] for o in range(lay[0], len(data) - 3, 1)
             if o % 4 and pincheck.PER_LO <= struct.unpack_from("<I", data, o)[0] < pincheck.PER_HI]
    assert glued, "the build has no unaligned peripheral window"
    out = pincheck.check_listing(lst, os.path.join(GL4, "DPOSMCP.BIN"), os.path.join(GL4, "l4int_notes.txt"),
                                 os.path.join(GL4, "gate_sections.txt"))
    assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], (out["mismatches"], out["unresolved"])
    assert len(out["stores"]) == 18 and all(s["port"] == "E" and s["where"].startswith("pe_") for s in out["stores"])


# ---- return 2 of L4-S, No. 132: bound of the old table forms — only an unsigned bypass (bhi or a …ls jump), flags not overwritten
CMP_R3_2, LDRB_R3_R1_R3 = 0xE3530002, 0xE7D13003


def _switch_a(head):
    """Form A (ldrb): ldr r1, =table; head(1, i_def) — 2 or 3 instructions; ldrb r3, [r1, r3]; add pc, pc, r3, lsl #2; nop;
    branches 0, 1, 2; default; byte table (0, 2, 4); literal."""
    hd0 = head(1, 0)
    i_use = 1 + len(hd0)
    i_case = i_use + 3
    i_def = i_case + 6
    i_tab = i_def + 2
    ws = [LDRLIT(1, 0, i_tab + 1)] + head(1, i_def) + [LDRB_R3_R1_R3, ADD_PC_R3, NOP, MOV(0, 1), BXLR, MOV(0, 2), BXLR,
                                                        MOV(0, 3), BXLR, MOV(0, 9), BXLR]
    return ws + [("d", 0 | 2 << 8 | 4 << 16), ("d", BASE + 4 * i_tab)]


def _bhi_r3(ih, idf):
    return [CMP_R3_2, B(8, BASE + 4 * (ih + 1), BASE + 4 * idf)]


def _direct(jump, mid=()):
    """Direct form: cmp r0, #2; [mid]; jump (add pc, pc, r0, lsl #2 with a condition); b default; three b to the branches; branch; default."""
    n = 1 + len(mid)
    i_t = n + 2                                           # first target: jump + 8
    i_end = i_t + 3
    ws = [0xE3500002] + list(mid) + [jump, B(0xE, BASE + 4 * (n + 1), BASE + 4 * (i_end + 2))]
    ws += [B(0xE, BASE + 4 * (i_t + k), BASE + 4 * i_end) for k in range(3)]
    return ws + [MOV(0, 1), BXLR, MOV(0, 9), BXLR]


def test_pincheck_jump_table_old_forms_with_unsigned_guard_resolved(tmp_path):
    """Old forms with an unsigned bypass — resolved as before: form A `cmp; bhi; ldrb; add pc` and direct `cmp; addls pc`."""
    for ws in (_switch_a(_bhi_r3), _direct(0x908FF100)):
        lst, b = E.build([("f", ws)], str(tmp_path))
        out = pincheck.check_listing(lst, b)
        assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], out["unresolved"]


@pytest.mark.parametrize("name,ws", [
    ("form A: bgt (signed)", _switch_a(lambda ih, idf: [CMP_R3_2, B(0xC, BASE + 4 * (ih + 1), BASE + 4 * idf)])),
    ("form A: bcc instead of bhi", _switch_a(lambda ih, idf: [CMP_R3_2, B(0x3, BASE + 4 * (ih + 1), BASE + 4 * idf)])),
    ("form A: cmp without a branch", _switch_a(lambda ih, idf: [CMP_R3_2, NOP])),
    ("form A: adds between cmp and bhi", _switch_a(lambda ih, idf: [CMP_R3_2, 0xE2911000, B(8, BASE + 4 * (ih + 2), BASE + 4 * idf)])),
    ("form A: tst between bhi and ldrb", _switch_a(lambda ih, idf: [CMP_R3_2, B(8, BASE + 4 * (ih + 1), BASE + 4 * idf), 0xE3110001])),
    ("form B: bgt", _switch_b(lambda ih, idf: [CMP_R2_2, B(0xC, BASE + 4 * (ih + 1), BASE + 4 * idf)])),
    ("direct: add pc without a condition", _direct(0xE08FF100)),
    ("direct: addgt pc (signed)", _direct(0xC08FF100)),
    ("direct: addls pc after adds", _direct(0x908FF100, [0xE2911000])),
    ("direct: addls pc after cmn", _direct(0x908FF100, [0xE3710001])),
], ids=lambda x: x if isinstance(x, str) else "")
def test_pincheck_jump_table_bound_not_unsigned_refused(name, ws, tmp_path):
    """No. 132: bound of the old forms without an unsigned bypass or with overwritten flags — "jump table without a bound"
    (pincheck before fix No. 132 accepted form A and the direct form here)."""
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), (name, out["unresolved"])


def test_pincheck_jump_table_form_a_entered_after_cmp_refused(tmp_path):
    """Form A: a jump straight to ldrb (bypassing cmp/bhi) — the bound is not proven."""
    ws = _switch_a(_bhi_r3)
    k = ws.index(MOV(0, 9))
    ws[k] = B(0xE, BASE + 4 * k, BASE + 4 * 3)                           # default: b to ldrb
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("there is a jump to one of its instructions" in u for u in out["unresolved"]), out["unresolved"]


REF_LISTINGS = [(d, n) for d, n in [("l2/a", "l2a_notes.txt"), ("l2/int", "l2int_notes.txt"), ("l3/a", None), ("l3/int", None),
                                    ("l3/ui", None), ("l4/a", None), ("l4/b", None), ("l4/int", "l4int_notes.txt")]]


@pytest.mark.parametrize("d", [d for d, _ in REF_LISTINGS])
def test_pincheck_ref_builds_still_clean(d):
    """No. 132 is stricter: all final builds in ref/ (with their notes files) still give 0/0 and full coverage."""
    base = os.path.join(REPO, "mcpscope/ref", d)
    notes = [f for f in sorted(os.listdir(base)) if f.endswith("_notes.txt")]
    if not os.path.exists(os.path.join(base, "gate_listing.lst")) or not notes:
        pytest.skip("no build")
    out = pincheck.check_listing(os.path.join(base, "gate_listing.lst"), os.path.join(base, "DPOSMCP.BIN"),
                                 os.path.join(base, notes[0]), os.path.join(base, "gate_sections.txt"))
    assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], (out["mismatches"], out["unresolved"][:5])



def _switch_a_ls(q):
    """Form A (ldrh) with an `addls pc` jump without bhi: ldr r1, =table; cmp r2, #2; q (add/adds r3, r2, r2); ldrh r3, [r1, r3];
    addls pc, pc, r3, lsl #2; b default; branches 0, 1, 2 (indices 6, 8, 10); default; halfword table (0, 2, 4); literal."""
    return [LDRLIT(1, 0, 16), CMP_R2_2, q, 0xE19130B3, 0x908FF103, B(0xE, BASE + 20, BASE + 48), MOV(0, 1), BXLR, MOV(0, 2),
            BXLR, MOV(0, 3), BXLR, MOV(0, 9), BXLR, ("d", 0 | 2 << 16), ("d", 4), ("d", BASE + 4 * 14)]


def test_pincheck_jump_table_form_a_ls_guard(tmp_path):
    """Form A with `addls pc` (without bhi): resolved; if `adds` between cmp and the jump overwrites the flags — "no bound"."""
    ws = _switch_a_ls(0xE0823002)                                        # add r3, r2, r2
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 0 and out["coverage"][0] == out["coverage"][1], out["unresolved"]
    ws = _switch_a_ls(0xE0923002)                                        # adds r3, r2, r2
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), out["unresolved"]


def test_pincheck_jump_table_conditional_index_load_refused(tmp_path):
    """Form A: `ldrbgt` (the table index is not always loaded) — "no bound"."""
    ws = _switch_a(_bhi_r3)
    ws[ws.index(LDRB_R3_R1_R3)] = 0xC7D13003
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), out["unresolved"]


# ---- return 3 of L4-S (review of return 2, M-1…M-3, and the cases checked by hand)
MSR_APSR_R0, MSR_CPSR_FC_R1 = 0xE128F000, 0xE129F001        # msr apsr_nzcvq, r0; msr cpsr_fc, r1 (capstone 5 does not mark the flags)


@pytest.mark.parametrize("name,ws", [
    ("cmp; msr apsr_nzcvq; bhi; ldrb; add pc",
     _switch_a(lambda ih, idf: [CMP_R3_2, MSR_APSR_R0, B(8, BASE + 4 * (ih + 2), BASE + 4 * idf)])),
    ("cmp; msr cpsr_fc; addls pc", _direct(0x908FF100, [MSR_CPSR_FC_R1])),
    ("cmp; msr apsr_nzcvq, #imm; addls pc", _direct(0x908FF100, [0xE328F20F])),
], ids=lambda x: x if isinstance(x, str) else "")
def test_pincheck_jump_table_msr_between_refused(name, ws, tmp_path):
    """M-1: MSR between cmp and the table jump changes the flags — "no bound" (on a83b1ed it passed with rc 0)."""
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), (name, out["unresolved"])


def _rodata_glue(tmp_path, code):
    """Words 0x43110186, 0x431101c7 in the .rodata section (window 0x01c74311 at +2); code(.rodata address) — function f."""
    n = len(code(0))
    rod = BASE + 4 * n
    extra = ["", "Disassembly of section .rodata:", "", f"{rod:08x} <rod>:",
             f"{rod:08x}:\t43110186 \t.word\t0x43110186", f"{rod + 4:08x}:\t431101c7 \t.word\t0x431101c7"]
    return E.build([("f", code(rod))], str(tmp_path), extra_lines=extra, bin_extra=struct.pack("<2I", 0x43110186, 0x431101C7))


def test_pincheck_glued_rodata_words_refused(tmp_path):
    """M-2, counterexample: two .rodata words taken by resolved loads, window 0x01c74311 not from the pool; the code
    `ldr r4, [r0]; str r1, [r4]` (r0 unknown) could write through it — a finding (on a83b1ed — rc 0)."""
    lst, b = _rodata_glue(tmp_path, lambda rod: [LDRLIT(2, 0, 6), 0xE5923000, 0xE5923004, 0xE5904000, 0xE5841000, BXLR,
                                                 ("d", rod)])
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("0x01c74311" in u for u in out["unresolved"]), out["unresolved"]


def test_pincheck_glued_code_words_not_pc_relative_refused(tmp_path):
    """M-2: words in a code section, but taken not by a [pc, #…] load (`add r2, pc, #8; ldr r0, [r2]; ldr r1, [r2, #4]`) — not the
    pool, the window is a finding (on a83b1ed — rc 0)."""
    lst, b = E.build([("f", [0xE28F2008, 0xE5920000, 0xE5921004, BXLR, ("d", 0x43110186), ("d", 0x431101C7)])], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("0x01c74311" in u for u in out["unresolved"]), out["unresolved"]


def test_pincheck_table_in_header_refused(tmp_path):
    """M-3: a table at an address below the load address (in the file header) is not read — "no bound" (on a83b1ed the header
    bytes were read as a table)."""
    ws = _switch_a(_bhi_r3)
    ws[-1] = ("d", BASE - 4)
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), out["unresolved"]


@pytest.mark.parametrize("name", ["different T at the form B entry", "ldrh …]! (form B with writeback)", "table past the end of the file"])
def test_pincheck_jump_table_hand_checked_cases_refused(name, tmp_path):
    """Cases checked by hand for return 2 (refused on a83b1ed too) — "no bound"."""
    if name.startswith("different T"):
        ws = [LDRLIT(3, 0, 20), 0xE3500000, B(0, BASE + 8, BASE + 16), LDRLIT(3, 3, 21), CMP_R2_2, B(8, BASE + 20, BASE + 64),
              ADD_R3_R3_R2, LDRH_R3_R3_R2, ADD_PC_R3, NOP, MOV(0, 1), BXLR, MOV(0, 2), BXLR, MOV(0, 3), BXLR, MOV(0, 9), BXLR,
              ("d", 0 | 2 << 16), ("d", 4), ("d", BASE + 72), ("d", BASE + 76)]
    elif name.startswith("ldrh"):
        ws = _switch_b(_bhi)
        ws[ws.index(LDRH_R3_R3_R2)] = 0xE1B330B2                       # ldrh r3, [r3, r2]!
    else:
        ws = _switch_b(_bhi)
        ws[-1] = ("d", BASE + 0x1000)
    lst, b = E.build([("f", ws)], str(tmp_path))
    out = pincheck.check_listing(lst, b)
    assert out["rc"] == 1 and any("jump table without a bound" in u for u in out["unresolved"]), (name, out["unresolved"])


# ---- the exception for the style kit's data (pincheck/kit_data.py); standing since 2026-12-26, no day is looked at
import hashlib  # noqa: E402
import kit_data  # noqa: E402
sys.path.insert(0, os.path.join(REPO, "tools"))
import armtc  # noqa: E402

KIT_WORDS = [0x11223344, 0x01C20890, 0x55667788, 0x00000007]              # one peripheral-region word, inside the symbol
KIT_AT = BASE + 5 * 4                                                     # address of the symbol after _kit_code()


def _kit_code(load=0xE1D300B0, off=0):
    """f: r3 = symbol + off, one load (default: ldrh r0, [r3]), return."""
    return ("f", [LDRLIT(3, 0, 4), load, MOV(0, 0), BXLR, ("d", KIT_AT + off)])


def _kit(tmp_path, monkeypatch, funcs=None, words=KIT_WORDS, name="fn_lin6", entry_words=None, edit=None, ok=True, more=()):
    data = struct.pack(f"<{len(words)}I", *(entry_words or words))
    monkeypatch.setattr(kit_data, "LIST", (kit_data.Entry(name, len(data), hashlib.sha256(data).hexdigest(), "test"),) + tuple(more))
    lst, b = E.build(funcs or [_kit_code(), (name, [("d", w) for w in words])], str(tmp_path))
    if edit:
        t = open(lst).read()
        assert edit[0] in t
        open(lst, "w").write(t.replace(*edit))
    return pincheck.check_listing(lst, b, kit_data_ok=ok)


def _kit_refused(out, why):
    assert out["rc"] == 1 and not out["exceptions"]
    assert any("word 0x01c20890 (peripheral region)" in u and "exception refused" in u and why in u for u in out["unresolved"]), \
        out["unresolved"]


def test_kit_data_accepted(tmp_path, monkeypatch):
    out = _kit(tmp_path, monkeypatch)
    assert out["rc"] == 0, out["unresolved"]
    x, = out["exceptions"]
    assert (x["symbol"], x["address"], x["words"]) == ("fn_lin6", KIT_AT, 1) and "2026-12-26" in x["decision"]
    assert kit_data.ASSUMPTION in out["assumptions"]


def test_kit_data_only_on_request_and_only_that_word(tmp_path, monkeypatch):
    """Without kit_data_ok (apps, pincheck.py alone) nothing changes; the same word outside the symbol stays unresolved."""
    out = _kit(tmp_path, monkeypatch, ok=False)
    assert out["rc"] == 1 and "exceptions" not in out and "exception" not in " ".join(out["unresolved"])
    out = _kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", [("d", w) for w in KIT_WORDS]), ("other", [("d", 0x01C20894)])])
    assert out["rc"] == 1 and len(out["unresolved"]) == 1 and "0x01c20894" in out["unresolved"][0], out["unresolved"]


@pytest.mark.parametrize("day", [(2026, 12, 23), (2026, 12, 25), (2027, 6, 1), (2031, 1, 1)])
def test_kit_data_holds_on_any_day(day, tmp_path, monkeypatch):
    """Standing exception (2026-12-26): the day does not matter. The clock of the process is moved; the module reads none."""
    import datetime, time
    t = datetime.datetime(*day, 12, 0).timestamp()
    monkeypatch.setattr(time, "time", lambda: t)
    assert not {"datetime", "time", "zoneinfo", "VALID_ON", "_today"} & set(vars(kit_data))
    out = _kit(tmp_path, monkeypatch)
    assert out["rc"] == 0 and len(out["exceptions"]) == 1, out["unresolved"]


def test_kit_data_list_is_the_five_tables_of_the_decision():
    """Names, lengths and SHA-256 the standing exception covers. A change here needs a new review."""
    assert [(e.name, e.length, e.sha256[:16]) for e in kit_data.LIST] == [
        ("px_fn_font_text15", 4953, "af84cef9d4f33328"), ("px_fn_font_text17", 6103, "3c1990862835bdc0"),
        ("px_fn_font_text20", 7322, "bec3c80177230c64"), ("fn_lin6", 128, "5ea4620397055201"), ("fn_pair_mid", 9016, "46b5dbe39156de2e")]
    assert kit_data.KIT_SYMBOLS == {e.name for e in kit_data.LIST} and len(kit_data.KIT_SYMBOLS) == 5


def test_kit_data_sixth_table_refused(tmp_path, monkeypatch):
    """A sixth table put on the list beside a listed one, with the right length and SHA-256: its word stays unresolved, the listed
    table keeps its exception."""
    six = [0x01C20894, 2]
    d6 = struct.pack("<2I", *six)
    out = _kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", [("d", w) for w in KIT_WORDS]), ("fn_sixth", [("d", w) for w in six])],
               more=(kit_data.Entry("fn_sixth", len(d6), hashlib.sha256(d6).hexdigest(), "test"),))
    assert out["rc"] == 1 and [x["symbol"] for x in out["exceptions"]] == ["fn_lin6"]
    assert len(out["unresolved"]) == 1 and "0x01c20894" in out["unresolved"][0] and "not one of the kit's" in out["unresolved"][0]


def test_kit_data_changed_bytes_refused(tmp_path, monkeypatch):
    _kit_refused(_kit(tmp_path, monkeypatch, entry_words=KIT_WORDS[:3] + [8]), "the bytes differ")


def test_kit_data_foreign_symbol_refused(tmp_path, monkeypatch):
    _kit_refused(_kit(tmp_path, monkeypatch, name="my_table"), "not one of the kit's")


def test_kit_data_length_refused(tmp_path, monkeypatch):
    """The symbol of the listing is longer than the entry."""
    w = [("d", x) for x in KIT_WORDS + [9]]
    _kit_refused(_kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", w)]), "length in the listing")


def test_kit_data_code_and_sections_refused(tmp_path, monkeypatch):
    d = [("d", x) for x in KIT_WORDS]
    # an instruction inside the symbol (its bytes are those of the entry)
    words = KIT_WORDS[:3] + [BXLR]
    _kit_refused(_kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", d[:3] + [BXLR])], words=words), "holds code")
    # data between functions, not after the code
    _kit_refused(_kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", d), ("g", [BXLR])]), "holds code")
    # the writable section
    label = f"{KIT_AT:08x} <fn_lin6>:"
    _kit_refused(_kit(tmp_path, monkeypatch, edit=(label, "Disassembly of section .data:\n\n" + label)), "not in the read-only data")
    # two symbols with the name
    _kit_refused(_kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", d), ("fn_lin6", [("d", 0)])]), "2 symbols")


def test_kit_data_word_across_edge_refused(tmp_path, monkeypatch):
    """The window 0x01c20890 starts in the last two bytes of the symbol and ends in the next one."""
    out = _kit(tmp_path, monkeypatch, [_kit_code(), ("fn_lin6", [("d", 1), ("d", 0x08900000)]), ("next", [("d", 0x000001C2)])],
               words=[1, 0x08900000])
    _kit_refused(out, "crosses the edge")


@pytest.mark.parametrize("name,load,off", [
    ("ldr of the word", 0xE5930000, 4), ("ldr at an unaligned address", 0xE5930000, 2), ("ldrd over the word", 0xE1C300D0, 0),
    ("ldm over the word", 0xE8930006, 0), ("ldr with an unknown index", 0xE7930001, 0), ("ldr of another word", 0xE5930000, 0),
    ("vldr d0", 0xED930B00, 0), ("vldmia r3, {d0}", 0xEC930B02, 0)])
def test_kit_data_word_load_refused(name, load, off, tmp_path, monkeypatch):
    """The entry is refused as a whole: a second peripheral-region word shows it when the first one is an aligned loaded word."""
    words = [0x11223344, 0x01C20894, 0x55667788, 0x01C20890]
    out = _kit(tmp_path, monkeypatch, [_kit_code(load, off), ("fn_lin6", [("d", w) for w in words])], words=words)
    _kit_refused(out, "word")
    assert any("touches the symbol" in u for u in out["unresolved"]), (name, out["unresolved"])


def test_kit_data_jump_into_symbol_refused(tmp_path, monkeypatch):
    out = _kit(tmp_path, monkeypatch, [("f", [BL(BASE, KIT_AT), MOV(0, 0), BXLR, MOV(0, 0), BXLR]), ("fn_lin6", [("d", w) for w in KIT_WORDS])])
    _kit_refused(out, "code jumps into")


# Real loads of an address from the data. C → the loader's toolchain and flags. "refused": the
# exception is refused; "listed": the analysis loses the pointer in memory, the load is in the list for the reviewer.
KIT_C = """
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
struct font { const u16 *cp; const void *g; const u8 *px; };
struct cfg { const struct font *f; };
struct two { u32 a, b; };
void entry(struct cfg *c, int n);
extern const u32 fn_lin6[32]; extern const struct font fnt;
#define NI __attribute__((noipa))
"""
KIT_C_WORDS = [1, 2, 3, 0x01C20890] + list(range(5, 33))
KIT_C_DATA = """
const u32 fn_lin6[32] = {""" + ", ".join(map(hex, KIT_C_WORDS)) + """};
const struct font fnt = {0, 0, (const u8 *)fn_lin6};
"""
KIT_FRAGMENTS = {
    "pointer from a structure at a known address": ("refused", """
NI static void use(const struct font *f, int n) { *(volatile u32 *)((const u32 *)f->px)[n] = 1; }
void entry(struct cfg *c, int n) { (void)c; use(&fnt, n); }"""),
    "pointer from a structure found through memory": ("listed", """
NI static void use(struct cfg *c, int n) { *(volatile u32 *)((const u32 *)c->f->px)[n] = 1; }
void entry(struct cfg *c, int n) { c->f = &fnt; use(c, n); }"""),
    "plain loop": ("refused", """
void entry(struct cfg *c, int n) { int i; (void)c; (void)n; for (i = 0; i < 32; i++) *(volatile u32 *)fn_lin6[i] = 1; }"""),
    "copy of pairs": ("refused", """
void entry(struct cfg *c, int n) { int i; struct two t; (void)n;
  for (i = 0; i < 16; i++) { t = ((const struct two *)fn_lin6)[i]; ((volatile u32 *)c)[0] = t.a; *(volatile u32 *)t.b = 1; } }"""),
    "conditional index": ("refused", """
void entry(struct cfg *c, int n) { const u32 *p = fn_lin6; if (n & 1) p += ((u32 *)c)[1]; *(volatile u32 *)*p = 1; }"""),
}


@pytest.mark.parametrize("opt", ["-Os", "-O2"])
@pytest.mark.parametrize("name", KIT_FRAGMENTS)
def test_kit_data_review_fragments(name, opt, tmp_path, monkeypatch):
    want, code = KIT_FRAGMENTS[name]
    d, run = str(tmp_path), lambda *a: subprocess.run([armtc.TC + a[0], *a[1:]], cwd=tmp_path, check=True, capture_output=True, text=True).stdout
    (tmp_path / "f.c").write_text(KIT_C + code + KIT_C_DATA)
    (tmp_path / "f.ld").write_text("SECTIONS { .text 0x43100000 : { *(.text.entry) *(.text*) *(.rodata*) } /DISCARD/ : { *(.ARM.exidx*) *(.comment) } }")
    run("gcc", "-marm", "-mcpu=cortex-a7", "-mfloat-abi=soft", opt, "-ffreestanding", "-fno-builtin", "-nostdlib", "-ffunction-sections",
        "-fdata-sections", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-T", "f.ld", "-e", "entry", "-o", "f.elf", "f.c")
    run("objcopy", "-O", "binary", "--only-section=.text", "f.elf", "f.raw")
    (tmp_path / "f.lst").write_text(run("objdump", "-d", "-j", ".text", "f.elf"))
    raw = (tmp_path / "f.raw").read_bytes()
    (tmp_path / "f.bin").write_bytes(struct.pack("<8I", 0x50434D44, 1, BASE, len(raw), 0, 0, 0, 0) + raw)
    data = struct.pack("<32I", *KIT_C_WORDS)
    monkeypatch.setattr(kit_data, "LIST", (kit_data.Entry("fn_lin6", 128, hashlib.sha256(data).hexdigest(), "test"),))
    out = pincheck.check_listing(os.path.join(d, "f.lst"), os.path.join(d, "f.bin"), kit_data_ok=True)
    if want == "refused":
        _kit_refused(out, "loads of 4 bytes or more" if not any("touches" in u for u in out["unresolved"]) else "touches the symbol")
        return
    assert out["exceptions"], out["unresolved"]
    assert any(at for _, _, at in out["kit_review"]), out["kit_review"]


def test_kit_data_changed_font_byte_in_real_image_refused(tmp_path, monkeypatch):
    """A real trial build with one changed font byte: listing and file agree, only the SHA-256 of that font does not."""
    import re, shutil
    src = tmp_path / "loader"
    src.mkdir()
    shutil.copy(os.path.join(HERE, "../build.sh"), src)
    shutil.copytree(os.path.join(HERE, "../src"), src / "src")
    font = src / "src/fnui/fonts/fn_font_text15.c"
    t = font.read_text()
    m = re.search(r"px_fn_font_text15\[\d+\] = \{\s*(\w+)", t)
    font.write_text(t[:m.start(1)] + str(int(m.group(1), 0) ^ 1) + t[m.end(1):])
    out_d = tmp_path / "out"
    subprocess.run(["sh", str(src / "build.sh"), str(out_d)], env={**armtc.env(), "LDR_FNUI_TEST": "1"}, check=True, capture_output=True)
    subprocess.run([sys.executable, os.path.join(REPO, "tools/mkplugin.py"), "pack", str(out_d / "loader.bin"), str(out_d / "loader.syms"),
                    str(out_d / "L.BIN")], check=True, capture_output=True)
    dump = lambda *a: subprocess.run([armtc.TC + "objdump", *a, str(out_d / "loader.elf")], check=True, capture_output=True, text=True).stdout
    (out_d / "l.lst").write_text(dump("-d", "-j", ".text") + dump("-D", "-j", ".data"))
    (out_d / "s.txt").write_text(dump("-h"))
    out = pincheck.check_listing(str(out_d / "l.lst"), str(out_d / "L.BIN"), None, str(out_d / "s.txt"), kit_data_ok=True)
    assert out["bin_match"] and out["rc"] == 1
    assert {x["symbol"] for x in out["exceptions"]} == {e.name for e in kit_data.LIST} - {"px_fn_font_text15"}
    stay = [u for u in out["unresolved"] if "(peripheral region) in the file" in u]
    assert stay and all("refused for px_fn_font_text15: the bytes differ (SHA-256)" in u for u in stay), stay


def test_short_dump_line_before_a_symbol_that_starts_with_zeros(tmp_path):
    """Loader 3.1.0: a data symbol whose last dump line is short, followed by a symbol that starts with zeros objdump skips
    ("..."). The character column of the short line belongs to that line only: before the fix it was read as 16 bytes, some of the
    skipped zeros counted as "covered by a character" and the rest was reported as not covered. Zeros are accepted only as zeros."""
    sys.path.insert(0, os.path.join(HERE, "pincheck"))
    import pincheck as PC
    load = 0x8000
    pay = struct.pack("<I", 0xE12FFF1E) + struct.pack("<2I", 0x43127450, 0x00000054) + bytes(8) + struct.pack("<2I", 1, 0x4311740C)
    lst = tmp_path / "t.lst"
    lst.write_text("\n".join([
        "", "t.elf:     file format elf32-littlearm", "", "Disassembly of section .text:", "",
        "00008000 <f>:", "    8000:\te12fff1e \tbx\tlr", "",
        "00008004 <tab_a>:", "    8004:\t43127450 00000054                       Pt.CT...", "",
        "0000800c <tab_b>:", "\t...", "    8014:\t00000001 4311740c                       .....t.C", ""]))

    def run(payload):
        funcs, words, bad, extra = PC.parse_listing(str(lst))
        assert not bad, bad
        out = {"unresolved": []}
        PC.check_bin(words, extra, struct.pack("<8I", 0x50434D44, 1, load, len(payload), 0, 0, 0, 0) + payload, out, {load})
        return [u for u in out["unresolved"] if "not covered" in u or "do not match" in u]
    assert run(pay) == []
    spoiled = bytearray(pay)
    spoiled[14] = 0x41                                   # a non-zero byte where the listing shows "...": must be reported
    assert run(bytes(spoiled)), "a non-zero byte in a skipped run was accepted"
