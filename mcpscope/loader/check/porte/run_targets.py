#!/usr/bin/env python3
"""Port E rules test (L1-B): build a target with the pemodel.c model and run all scenarios.

    python3 run_targets.py ref|fw_core|r7j|l1a [--bad N] [--repo ROOT] [--loader-dir DIR] [--json]

Targets: ref — the test's reference (targets/ref.c, --bad N introduces violation N); fw_core — the current core
fw/core/fpga_bus.c (calibration of the test per the loader spec); r7j — the r7j loader's own port E code
(patch/plugin/loader_c4.c); l1a — the new loader (folder mcpscope/loader/ of branch L1-A, attachment point
targets/l1a_map.h). Target sources are copied into a temporary folder and are not changed.
Exit: 0 — no violations; 1 — there are some; 2 — build failed.
"""
import argparse, collections, hashlib, json, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
R7J_BEGIN = "/* ---- FPGA register bus on port E"
R7J_END = "/* ---- ESP over SPI0"


def sha(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def prepare(target, repo, src, loader_dir):
    """Puts copies of the target sources into src; returns a list of (file, sha256) of what was checked."""
    used = []
    if target == "fw_core":
        for f in ("fpga_bus.c", "fpga_bus.h"):
            p = os.path.join(repo, "fw/core", f)
            shutil.copy(p, src)
            used.append(("fw/core/" + f, sha(p)))
    elif target == "r7j":
        p = os.path.join(repo, "patch/plugin/loader_c4.c")
        text = open(p, encoding="utf-8").read()
        a, b = text.index(R7J_BEGIN), text.index(R7J_END)
        block = text[a:b]
        line0 = text[:a].count("\n") + 1
        open(os.path.join(src, "r7j_porte.c"), "w", encoding="utf-8").write(block)
        used.append(("patch/plugin/loader_c4.c", sha(p)))
        used.append((f"  cut out: lines {line0}–{line0 + block.count(chr(10)) - 1}",
                     hashlib.sha256(block.encode()).hexdigest()))
    elif target == "l1a":
        if not loader_dir:
            raise SystemExit("l1a: --loader-dir is required (folder mcpscope/loader of branch L1-A)")
        for root, _, files in os.walk(loader_dir):
            if os.path.relpath(root, loader_dir).startswith("check"):
                continue
            for f in files:
                if f.endswith((".c", ".h")):
                    shutil.copy(os.path.join(root, f), src)
                    used.append((os.path.relpath(os.path.join(root, f), loader_dir), sha(os.path.join(root, f))))
    return used


def run(target, bad=0, repo=None, loader_dir=None, strict=False):
    repo = repo or os.path.abspath(os.path.join(HERE, "../../../.."))
    tmp = tempfile.mkdtemp(prefix="porte_")
    try:
        src = os.path.join(tmp, "src")
        os.mkdir(src)
        used = prepare(target, repo, src, loader_dir)
        exe = os.path.join(tmp, "t")
        cmd = ["gcc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
               "-Wno-sign-compare", "-I" + HERE, "-I" + os.path.join(HERE, "targets"), "-I" + src,
               "-DBAD=%d" % bad, os.path.join(HERE, "pemodel.c"), os.path.join(HERE, "targets", target + ".c"), "-o", exe]
        b = subprocess.run(cmd, capture_output=True, text=True)
        if b.returncode:
            return {"target": target, "build_error": b.stderr, "rc": 2, "used": used}
        env = dict(os.environ, CHK_STRICT="1" if strict else "0")
        r = subprocess.run([exe], capture_output=True, text=True, env=env, timeout=300)
        lines = r.stdout.splitlines()
        tags = collections.Counter()
        for ln in lines:
            m = re.match(r"^(VIOL|WARN) (\S+) ", ln)
            if m:
                tags[(m.group(1), m.group(2))] += 1
        return {"target": target, "bad": bad, "rc": r.returncode, "out": lines, "used": used,
                "tags": {f"{k[0]} {k[1]}": v for k, v in sorted(tags.items())}}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("target", choices=["ref", "fw_core", "r7j", "l1a"])
    ap.add_argument("--bad", type=int, default=0)
    ap.add_argument("--repo")
    ap.add_argument("--loader-dir")
    ap.add_argument("--strict", action="store_true", help="count warnings as violations")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--full", action="store_true", help="print all violation lines")
    a = ap.parse_args()
    res = run(a.target, a.bad, a.repo, a.loader_dir, a.strict)
    if a.json:
        print(json.dumps(res, ensure_ascii=False, indent=1))
        return res["rc"]
    print("target:", a.target, "BAD=%d" % a.bad if a.target == "ref" else "")
    for f, h in res["used"]:
        print("  source:", f, h)
    if "build_error" in res:
        print(res["build_error"])
        return 2
    for k, v in res["tags"].items():
        print(f"  {k}: {v}")
    shown = res["out"] if a.full else [l for l in res["out"] if l.startswith("VIOL")][:40]
    for l in shown:
        print("   ", l)
    print(res["out"][-1])
    return res["rc"]


if __name__ == "__main__":
    sys.exit(main())
