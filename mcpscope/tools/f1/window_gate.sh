#!/bin/sh
# F1.2-A: build gate "PE0 receive window" (task F1.2-A, item 3).
#   sh mcpscope/tools/f1/window_gate.sh <build_f1.sh build folder> <output folder> [PCK_DLY]
# 1) the build is repeated in the working folder <WG_RBASE>/wg_<build folder name> with the same sources, placement and routing (from r.tcl), with
#    set_option -gen_sdf 1 (SDF does not affect placement); s.bin must match the original build — otherwise stop;
# 2) s.sdf → window_f12.py (calibration — SDF of the F1.1 b1 build, mcpscope/ref/f12/a/b1/s.sdf.gz, PCK 20) with PCK_DLY (default —
#    from mcpscope/fpga/mcb_rx.v). Code 0 — "WINDOW RESULT: PASS". The wg_* working folders are deleted; s.sdf.gz and window.txt/json go to the output.
# Move-B (2026-12-09): everything on this machine (previously the repeated build ran on ROG over ssh); the original build is read only.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd)
B=$(cd "$1" && pwd); O=$2; mkdir -p "$O"
P=${3:-$(sed -n "s/.*parameter \[6:0\]  PCK_DLY = 7'd\([0-9]*\).*/\1/p" "${WG_RX:-$ROOT/mcpscope/fpga/mcb_rx.v}")}   # F1.4-I: WG_RX — mcb_rx.v of the build
# F1.4-A: WG_RBASE — working folder of the repeated build (the cycle's own folder): a path or a name under ~/dpos-data/scratch/fpga; default — mcpscope-f12
RB=${WG_RBASE:-mcpscope-f12}; case $RB in /*) ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/$RB ;; esac
F=$RB/wg_$(basename "$B")
mkdir -p "$RB"
# F1.4-I: WG_BUILD — the build procedure (default mcpscope/fpga/build_f1.sh; FAST — mcpscope/fpga/fast/build_f2.sh, F2-E): the build is
# repeated with it too, otherwise s.bin will not match (a different pin file, different constraints).
WB=${WG_BUILD:-$H/../../fpga/build_f1.sh}
WB=$(cd "$(dirname "$WB")" && pwd)/$(basename "$WB")   # full path: a cd into the build folder follows
rm -rf "$F" "$F.src"; mkdir -p "$F.src"
( set -e; cd "$B"; cp $(sed -n 's/^add_file //p' r.tcl | grep -v -e t.sdc -e pins_loc.cst) scope_eq176.cst "$F.src/"
  [ -f loc.cst ] && { cp loc.cst "$F.src/"; export LOC=1; }   # F2-E: build with loc.cst (K1-V), like ssram_scan.sh
  [ -f loc_o4.cst ] && cp loc_o4.cst "$F.src/"   # F2-N: FAST — locations of the lane 6 select cells (build_f2.sh appends them after loc.cst)
  [ -f scope_eq176_d12.cst ] && cp scope_eq176_d12.cst "$F.src/"   # P-5 Z1: FAST 12 mA — the build's pin file (with LOC=1 it is not in add_file)
  [ -f scope_eq176_d24.cst ] && cp scope_eq176_d24.cst "$F.src/"   # P-6 Z2: FAST 24 mA — the same
  [ -f osnova.v ] && cp osnova.v "$F.src/"   # F2-E: the FAST build (build_f2.sh) checks the lane clocks against osnova.v
  PL=$(sed -n 's/^set_option -place_option //p' r.tcl); RT=$(sed -n 's/^set_option -route_option //p' r.tcl)
  export GOAL=$(sed -n 's/^set_option -opt_goal //p' r.tcl) MAP=$(sed -n 's/^set_option -map_option //p' r.tcl)
  export GFREQ=$(sed -n 's/^set_option -global_freq //p' r.tcl) REPL=$(sed -n 's/^set_option -replicate_resources //p' r.tcl)
  sed -e 's/^set_option -bit_security 0/set_option -bit_security 0\nset_option -gen_sdf 1/' "$WB" > "$F.sh"
  grep -q gen_sdf "$F.sh"
  bash "$F.sh" "$F.src" "$F" $PL $RT > /dev/null
  cmp "$B/impl/pnr/s.bin" "$F/impl/pnr/s.bin" && echo 's.bin with SDF = s.bin of the build' ) | tee "$O/window_gate_build.txt"
# F1.4-A: previously a cmp failure was lost in the pipeline with tee (the gate went on with the SDF of another build) — now stop, code 3
grep -q 's.bin with SDF = s.bin of the build' "$O/window_gate_build.txt" || { echo "s.bin of the repeated build with SDF did not match — the window is not computed"; rm -rf "$F" "$F.src" "$F.sh"; exit 3; }
cp "$F/impl/pnr/s.sdf" "$O/s.sdf"
rm -rf "$F" "$F.src" "$F.sh"
gzip -f "$O/s.sdf"
rc=0
python3 "$H/window_f12.py" "$O/s.sdf.gz" --pck-built "$P" --pck "$P" --cal "$ROOT/mcpscope/ref/f12/a/b1/s.sdf.gz" --cal-pck 20 \
  --paths --json "$O/window.json" > "$O/window.txt" || rc=$?
cat "$O/window.txt"
exit $rc
