#!/usr/bin/env python3
"""The "pins" gate for a build of the processor program (L1-B; loader spec; reviews S-4, P1-1, P1-4). Closed by default:
exit code 0 only if everything passed. No manifest is taken from outside: every run rebuilds the image and builds the listing itself.

  check   — rebuild right here (the author's build.sh, toolchain 14.2.rel1, tools/armtc.py) → packing with tools/mkplugin.py → the
            image must match the checked one byte for byte; the listing and the section table are built by objdump of the same
            toolchain from the rebuilt ELF (`objdump -d -j .text` + `objdump -D -j .data`, `objdump -h`) and put into --out; the
            port E test on the same sources; pincheck on this listing with the notes file:
              python3 gate.py check --loader-dir LOADER_DIR --bin IMAGE.BIN --notes NOTES.txt --out DIR
              python3 gate.py check --plugin-commit COMMIT --bin IMAGE.BIN --notes NOTES.txt --out DIR   (r7j etc.)
  listing — only rebuild, comparison and listing (for mknotes.py), no check.
The rebuild runs on this machine, in its own temporary folder under ~/dpos-data/scratch/build/ (always removed), with the toolchain
at an absolute path (TC from the environment has no effect); where and with which toolchain the rebuild ran is printed in the
summary (review P2-2). Not checked (always printed): the length of delays on the device (review S-3) and what pincheck lists.
"""
import argparse, hashlib, io, os, shutil, subprocess, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "../../.."))
sys.path.insert(0, os.path.join(HERE, "porte"))
sys.path.insert(0, os.path.join(HERE, "pincheck"))
sys.path.insert(0, os.path.join(REPO, "tools"))
import armtc  # noqa: E402
import kit_data  # noqa: E402
import pincheck  # noqa: E402
import run_paths  # noqa: E402
import run_targets  # noqa: E402

class GateError(Exception):
    pass


def sha(b):
    return hashlib.sha256(b).hexdigest()


def source_tar(a):
    """→ (tar bytes of the sources, build command, ELF folder, ELF name, bin name, syms name)."""
    if a.loader_dir:
        tar = subprocess.run(["tar", "-C", a.loader_dir, "-cf", "-", "build.sh", "src"], capture_output=True, check=True).stdout
        return tar, "sh build.sh $PWD/out >/dev/null", "out", "loader.elf", "loader.bin", "loader.syms"
    tar = subprocess.run(["git", "-C", REPO, "archive", a.plugin_commit, "patch/plugin", "patch/loader", "fw/core"],
                         capture_output=True, check=True).stdout
    return tar, f"cd patch/plugin && sh build.sh {a.plugin_src} >/dev/null && cd ../..", "patch/plugin", "plugin.elf", \
        "plugin.bin", "plugin.syms"


def rebuild(a, out):
    tar, build, edir, elf, binn, syms = source_tar(a)
    sums = {}
    with tarfile.open(fileobj=io.BytesIO(tar)) as t:
        for m in t.getmembers():
            if m.isfile():
                sums[m.name] = sha(t.extractfile(m).read())
    tc = armtc.TC
    sh = (f"{build} && cd {edir} && ({tc}objdump -d -j .text {elf}; {tc}objdump -D -j .data {elf}) > listing.lst "
          f"&& {tc}objdump -h {elf} > sections.txt")
    with armtc.build_dir("gate") as d:
        with tarfile.open(fileobj=io.BytesIO(tar)) as t:
            t.extractall(d, filter="data")
        try:
            r = subprocess.run(["sh", "-c", sh], cwd=d, env=armtc.env(), capture_output=True, timeout=900)
        except (OSError, subprocess.TimeoutExpired) as e:
            raise GateError(f"rebuild impossible: {e}")
        if r.returncode:
            raise GateError(f"rebuild failed (code {r.returncode}): {r.stderr.decode(errors='replace')[-300:]}")
        os.makedirs(out, exist_ok=True)
        try:
            for f in (binn, syms, "listing.lst", "sections.txt"):
                shutil.copyfile(os.path.join(d, edir, f), os.path.join(out, f))
        except OSError as e:
            raise GateError(f"rebuild did not produce a file: {e}")
    image = os.path.join(out, "DPOSMCP.BIN")
    subprocess.run([sys.executable, os.path.join(REPO, "tools/mkplugin.py"), "pack", os.path.join(out, binn),
                    os.path.join(out, syms), image], check=True, capture_output=True)
    with open(os.path.join(out, "SOURCES.sha256"), "w") as f:
        for p, h in sorted(sums.items()):
            f.write(f"{h}  {p}\n")
    return image, os.path.join(out, "listing.lst"), os.path.join(out, "sections.txt"), sums


def compare(rebuilt, given):
    """The image going to the device = the one rebuilt from sources, byte for byte."""
    a, b = open(rebuilt, "rb").read(), open(given, "rb").read()
    return sha(a), sha(b), a == b


def do(a, check):
    try:
        image, lst, secs, sums = rebuild(a, a.out)
    except (GateError, subprocess.CalledProcessError) as e:
        print("REFUSED:", e)
        return 2
    got, want, same = compare(image, a.bin)
    print(f"rebuilt from sources ({len(sums)} files, sums in {os.path.join(a.out, 'SOURCES.sha256')}):\n  {got}")
    print(f"checked image:\n  {want}")
    if not same:
        print("REFUSED: the image does not match the rebuilt one — the link between sources and image is not established")
        return 1
    print(f"listing (built from the rebuilt ELF): {lst}  sha256 {sha(open(lst, 'rb').read())}")
    if not check:
        return 0
    ok = True
    r = run_targets.run("l1a", 0, REPO, a.loader_dir) if a.loader_dir else run_targets.run(a.porte_target, 0, REPO)
    viol = [l for l in r.get("out", []) if l.startswith("VIOL")]
    warn = [l for l in r.get("out", []) if l.startswith("WARN")]
    print(f"port E test: {'did not build' if 'build_error' in r else f'violations {len(viol)}, warnings {len(warn)}'}")
    for f, h in r.get("used", []):
        if "pe_bus" in f or "loader_c4" in f or "cut out" in f:
            print(f"  {f} {h}")
    ok &= r.get("rc") == 0
    if a.loader_dir and os.path.exists(os.path.join(a.loader_dir, "src", "ldr_fpga.c")):
        # L4.1: loader paths — charge flag, power-off, identification and lockout, the window after the ESP module loads the FPGA design
        p = run_paths.run(a.loader_dir)
        if "build_error" in p:
            print("port E test along the loader paths: build failed")
        else:
            print(f"port E test over loader paths: scenarios {len(p['scen'])}, violations "
                  f"{sum(v[0] for v in p['scen'].values())}, warnings {sum(v[1] for v in p['scen'].values())}; output collisions "
                  f"on D {p['meet']}; stock firmware FPGA exchange function calls {p['stock_calls']}; port writes in stock "
                  f"mode {len(p['factory_writes'])}")
            for f, h in p.get("used", []):
                print(f"  {f} {h}")
        ok &= p.get("rc") == 0 and p.get("meet") == 0 and p.get("stock_calls") == 0 and not p.get("factory_writes")
    pc = pincheck.check_listing(lst, a.bin, a.notes, secs, kit_data_ok=bool(a.loader_dir))   # the exception: loader only
    pend = [e for e in pc["ext_calls"] if e.get("pending")]
    print(f"pincheck: listing = image {pc.get('bin_match')}; coverage {pc['coverage'][0]}/{pc['coverage'][1]}; "
          f"PIO write sites {len(pc['stores'])}; discrepancies {len(pc['mismatches'])}; unresolved {len(pc['unresolved'])} "
          f"(of them awaiting decision: {len(pend)}); calls outside the listing {len(pc['ext_calls'])}")
    for x in pc.get("exceptions", []):
        print(f"  EXCEPTION used, valid on {x['valid_on']} only: {x['symbol']} at {x['address']:08x}, {x['length']} bytes, "
              f"sha256 {x['sha256']}: {x['words']} data words cleared; {x['reason']}")
    if pc.get("kit_review"):
        n = sum(len(v) for _, _, v in pc["kit_review"])
        print(f"  for review (kit data exception): {n} loads of 4 bytes or more through a pointer the analysis does not know, in "
              f"{len(pc['kit_review'])} functions that take the address of the data (*) or are reachable from those; none may read the data:")
        for name, takes, at in pc["kit_review"]:
            print(f"    {'*' if takes else ' '} {name}: {' '.join(f'{x:08x}' for x in at) or 'none'}")
    for u in pc["unresolved"][:40]:
        print("  unresolved:", u[:240])
    for m in pc["mismatches"][:40]:
        print("  mismatch:", m["where"], m["msg"])
    ok &= pc["rc"] == 0
    print("not checked:")
    for s in ["length of delays on the device (the delay implementation) — neither by this nor by any other tool (review S-3)"] + \
            pincheck.NOT_CHECKED[1:2] + pincheck.NOT_CHECKED[3:] + ([kit_data.ASSUMPTION] if pc.get("exceptions") else []):
        print("  - " + s)
    print(f"rebuild done: {armtc.where()}")
    print("GATE RESULT:", "passed" if ok else "NOT passed")
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("check", "listing"):
        p = sub.add_parser(name)
        g = p.add_mutually_exclusive_group(required=True)
        g.add_argument("--loader-dir")
        g.add_argument("--plugin-commit")
        p.add_argument("--plugin-src", default="launcher.c")
        p.add_argument("--porte-target", default="r7j")
        p.add_argument("--bin", required=True)
        p.add_argument("--out", required=True)
        if name == "check":
            p.add_argument("--notes", required=True)
    a = ap.parse_args(argv)
    print(f"rebuild: {armtc.where()}")
    return do(a, a.cmd == "check")


if __name__ == "__main__":
    sys.exit(main())
