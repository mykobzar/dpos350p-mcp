#!/bin/sh
# F1.1 (No. 207): full list of flip-flops in the distributed memory (SSRAM) blocks of a Gowin build and the initial value bit.
#   sh mcpscope/tools/f1/ssram_scan.sh <build_f1.sh build folder> <output folder>
# F1.4-B: the repeated build takes the opt_goal/map_option/global_freq/replicate_resources parameters from r.tcl (like window_gate.sh, No. 261).
# 1) the build is repeated in the working folder <SS_RBASE>/scan_<build folder name> with the same sources, placement and routing (from r.tcl), with
#    a full-sampling timing report (setup and hold, 60 000 paths each, one per endpoint) and the post-PnR netlist s.vo; s.bin must
#    match the original build (the report and the netlist do not affect placement) — otherwise stop;
# 2) reg_locs.py: the location of each flip-flop of s.vo; flip-flops without a location — a second pass with report_timing -from/-to by their names;
# 3) ssram_regs.py (apicula, tabbypy3 from oss-cad-suite) on s.fs of the ORIGINAL build: CFUs in SSRAM mode, flip-flops in them, RESET bit against INIT.
# Code 0 — every flip-flop has one location, there are no flip-flops in SSRAM blocks, the RESET bit = INIT everywhere. The scan_* working folders are deleted.
# Move-B (2026-12-09): everything on this machine (previously the repeated build and apicula ran on ROG over ssh); the original build is read only.
set -e
H=$(cd "$(dirname "$0")" && pwd)
PY="${PY:-python3}"
B=$(cd "$1" && pwd); O=$2; mkdir -p "$O"
# F1.4-B: SS_RBASE — the working folder (the cycle's own folder): a path or a name under ~/dpos-data/scratch/fpga; default — mcpscope-f11
RB=${SS_RBASE:-mcpscope-f11}; case $RB in /*) ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/$RB ;; esac
F=$RB/scan_$(basename "$B")   # working folder (the original build is read only)
mkdir -p "$RB"
run_full() {   # $1 — extra report_timing lines (file)
  cp "$1" "$F.extra"
  ( set -e; rm -rf "$F" "$F.src"; mkdir -p "$F.src"; cd "$B"; cp $(sed -n 's/^add_file //p' r.tcl | grep -v -e t.sdc -e pins_loc.cst) scope_eq176.cst "$F.src/"
    [ -f loc.cst ] && { cp loc.cst "$F.src/"; export LOC=1; }   # K1-G: build with loc.cst (K1-V) — build_f1.sh concatenates the pin file
    [ -f loc_o4.cst ] && cp loc_o4.cst "$F.src/"   # F2-N: FAST — locations of the lane 6 select cells (build_f2.sh appends them after loc.cst)
    [ -f scope_eq176_d12.cst ] && cp scope_eq176_d12.cst "$F.src/"   # P-5 Z1: FAST 12 mA — the build's pin file (with LOC=1 it is not in add_file)
    [ -f scope_eq176_d24.cst ] && cp scope_eq176_d24.cst "$F.src/"   # P-6 Z2: FAST 24 mA — the same
    [ -f osnova.v ] && cp osnova.v "$F.src/"   # F2-E: the FAST build (build_f2.sh) checks the lane clocks against osnova.v
    PL=$(sed -n 's/^set_option -place_option //p' r.tcl); RT=$(sed -n 's/^set_option -route_option //p' r.tcl)
    export GOAL=$(sed -n 's/^set_option -opt_goal //p' r.tcl) MAP=$(sed -n 's/^set_option -map_option //p' r.tcl)
    export GFREQ=$(sed -n 's/^set_option -global_freq //p' r.tcl) REPL=$(sed -n 's/^set_option -replicate_resources //p' r.tcl)
    sed -e 's/report_timing -setup -max_paths 3000 -max_common_paths 1/report_timing -setup -max_paths 60000 -max_common_paths 1/' \
        -e 's/report_timing -hold -max_paths 300 -max_common_paths 1/report_timing -hold -max_paths 60000 -max_common_paths 1/' \
        -e "/^report_timing -hold/r $F.extra" \
        -e 's/^set_option -bit_security 0/set_option -bit_security 0\nset_option -gen_verilog_sim_netlist 1/' \
        "$F.build_f1.sh" > "$F.sh"
    bash "$F.sh" "$F.src" "$F" $PL $RT > /dev/null
    cmp "$B/impl/pnr/s.bin" "$F/impl/pnr/s.bin" && echo 's.bin of the full-sampling build = s.bin of the build' )
  cp "$F/impl/pnr/s_tr_content.html" "$F/impl/pnr/s.vo" "$O/"
}
[ -n "$BUILD_SH" ] || BUILD_SH="$H/../../fpga/build_f1.sh"
cp "$BUILD_SH" "$F.build_f1.sh"
: > "$O/extra.tcl"
run_full "$O/extra.tcl"
if ! "$PY" "$H/reg_locs.py" "$O/s_tr_content.html" "$O/s.vo" "$O/regs.json" > "$O/reg_locs.txt"; then
  N=$(sed -n 's/^  no location: [A-Z]* //p' "$O/reg_locs.txt" | tr '\n' ' ')
  for k in "-setup -from" "-setup -to" "-hold -from"; do
    echo "report_timing $k [get_regs {$N}] -max_paths 500 -max_common_paths 5"; done > "$O/extra.tcl"
  run_full "$O/extra.tcl"
  "$PY" "$H/reg_locs.py" "$O/s_tr_content.html" "$O/s.vo" "$O/regs.json" > "$O/reg_locs.txt" || { cat "$O/reg_locs.txt"; exit 1; }
fi
cat "$O/reg_locs.txt"
rc=0
"${IV:-$HOME/opt/fpga/oss-cad-suite/bin}/tabbypy3" "$H/ssram_regs.py" "$B/impl/pnr/s.fs" "$O/regs.json" 2>/dev/null > "$O/ssram_regs.txt" || rc=1
cat "$O/ssram_regs.txt"
gzip -f "$O/s_tr_content.html"; gzip -f "$O/s.vo"
rm -rf "$F" "$F.src" "$F.sh" "$F.extra" "$F.build_f1.sh"
exit $rc
