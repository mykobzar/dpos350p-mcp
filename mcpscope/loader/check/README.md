# Pin check of the CPU program (loader and apps)

Two tools for the pin gate of a loader or app build.

| tool | what it does | run |
|---|---|---|
| `porte/` — port E rule test | the target's port E code is built for the PC (x86-64, Linux); every read and write of PIO registers is caught; a register model (R11 datasheet) and a board model check rules E1…E5, output contention, spurious writes, PE22/PE24, foreign pins on every write with time accounting | `python3 porte/run_targets.py ref\|fw_core\|r7j\|l1a [--loader-dir …]` → 0 = no violations |
| `pincheck/` — list of code places from the listing (closed by default) | from `objdump -d` of the built file finds every write to the PIO registers of all ports, converts it to pins and checks against the pin table (`pincheck/pins_s0.py`); everything unresolved (instructions, calls outside the listing, marked addresses) is a refusal until resolved by a notes file; checks the listing against the file | `python3 pincheck/pincheck.py LISTING.lst --bin FILE.BIN [--sections SECTIONS.txt] [--notes NOTES.txt]` → 0 = no mismatches and nothing unresolved |
| `pincheck/mknotes.py`, `fwcalls.py` | notes file: stock-firmware calls from `notes/fw_reasons.txt` + closure over `dpos_named.c`; build places — `notes/*_manual.txt` | `python3 pincheck/mknotes.py L.lst --bin B.BIN --manual M.txt -o NOTES.txt` |
| `gate.py` — pin gate | `check`: rebuilds the image itself in place (toolchain `~/opt/arm-gnu-toolchain-14.2.rel1-…`, temporary folder under `~/dpos-data/scratch/build/`; where and with which toolchain is in the result), compares with the checked file byte for byte, builds the listing and section table from the rebuilt ELF, runs the port E test and pincheck; `listing`: rebuild and listing only (for mknotes) | `python3 gate.py check --loader-dir FOLDER --bin IMAGE --notes NOTES --out FOLDER` (r7j: `--plugin-commit 6270317`) |

**Standing exception for the style kit's data:** `pincheck/kit_data.py` clears the message "word … (peripheral region) in the file"
for words wholly inside five named data symbols of the style kit (three fonts, two colour tables), bound to their name, length and
SHA-256. It holds while no byte of them changes — the day is not looked at; a changed byte, length or name, a word outside the
symbol, a sixth table, or any doubt leaves the word unresolved.
Only `gate.py` with `--loader-dir`
uses it and prints every exception used, and the loads "for review" that the reviewer of the build must read; `pincheck.py` alone, app gates and `--plugin-commit` do not.

Self-test of the tools: `pytest -q test_check.py --basetemp <folder>` (reference, 24 deliberately wrong variants, jump table of kind B and literal
merging, calibration on `fw/core/fpga_bus.c` and r7j, ARM fragments with violations). Needs Python with `capstone` (`.venv`) and `gcc` for x86-64.

**Connecting a new loader (L1-A):** fill `porte/targets/l1a_map.h` (name of the port E file and its functions), then
`python3 porte/run_targets.py l1a --loader-dir <copy of mcpscope/loader of the L1-A branch>`; for the listing, the L1-A build writes
`objdump -d` (like `patch/plugin/build.sh`); run `pincheck.py` on it with `--bin` of the image.
