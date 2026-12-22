#!/bin/bash
# fnirsi-fm R3-b: proof that the base copy is harmless (per the RADIO FPGA spec): the BASE design (osnova.v, GEN = 1, default s9_ana
# parameters) is built by Gowin twice with the same base project script build_f1.sh (copied to a temp directory, its hash is
# in the output): (a) from the base sources mcpscope/fpga (read only), (b) from the copy common/fpga/base. The s.bin files must
# match byte for byte. Exit: 0 — match; 1 — differ; 2 — no build (license, error).
#   bash radio/common/fpga/base_eq.sh [output dir]   (default ~/dpos-data/scratch/radio_build/base_eq)
# Nothing goes to the device; the base project is not changed (files are only read from it).
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$(dirname "$0")/../../.." && pwd)        # repository root
M=$R/mcpscope/fpga
CST=$R/patch/fpga/scope/scope_eq176.cst
O=${1:-${DPOS_DATA:-$HOME/dpos-data}/scratch/radio_build/base_eq}
rm -rf "$O"; mkdir -p "$O/src_base" "$O/src_copy"
cp "$M/build_f1.sh" "$O/build_f1.sh"
FILES="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v osnova.v"
for f in $FILES; do cp "$M/$f" "$O/src_base/"; cp "$H/base/$f" "$O/src_copy/"; done
cp "$CST" "$O/src_base/"; cp "$H/base/scope_eq176.cst" "$O/src_copy/"
{ echo "build_f1.sh of the base: $(sha256sum < "$O/build_f1.sh" | cut -c1-64)"
  echo "base commit: $(git -C "$R" log -1 --format=%H)"
  echo "source differences (base → copy):"; for f in $FILES scope_eq176.cst; do cmp -s "$O/src_base/$f" "$O/src_copy/$f" || echo "  $f"; done; } > "$O/eq.txt"
( bash "$O/build_f1.sh" "$O/src_base" "$O/b_base" > "$O/b_base.out" 2>&1 ) &
( bash "$O/build_f1.sh" "$O/src_copy" "$O/b_copy" > "$O/b_copy.out" 2>&1 ) &
wait
for b in b_base b_copy; do [ -f "$O/$b/impl/pnr/s.bin" ] || { echo "no build $b:"; cat "$O/$b.out"; cat "$O/eq.txt"; exit 2; }; done
{ sha256sum "$O/b_base/impl/pnr/s.bin" "$O/b_copy/impl/pnr/s.bin"
  if cmp -s "$O/b_base/impl/pnr/s.bin" "$O/b_copy/impl/pnr/s.bin"; then echo "RESULT: OSNOVA s.bin from the copy = from the base (byte for byte) ✅"; r=0
  else echo "RESULT: s.bin DIFFERENT ❌"; r=1; fi; } >> "$O/eq.txt"
cat "$O/eq.txt"
grep -q "byte for byte" "$O/eq.txt"
