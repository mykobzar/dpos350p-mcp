#!/bin/sh
# Simulation bench of the OSNOVA (base) FPGA design (F1-A) on this machine: all S1 test scenarios against the C1 reference (tools/c1/ref, tools/c1/sim — import only).
#   sh mcpscope/tools/f1/run_sim.sh [scenario…]     → exit 0 — the OK verdict everywhere and the CSI frames match the reference bit for bit
# What it does: vectors and the loader trace (gen_f1.py, ldr_trace.py), the FPGA design sources (mcpscope/fpga), the bench and the models — straight into the working
# folder <F1_RDIR>/f1a-sim-<time>-<pid>/src; iverilog (oss-cad-suite) — one bench build per OSC half-period; runs in parallel
# (≤ 8); logs and frame records — to OUT; the working folder is deleted, the vvp processes of this run are checked.
# Move-B (2026-12-09): everything on this machine (previously the bench build and the runs were on ROG over ssh).
# F1-S: runs app2…app5 (trace of the real C1TEST code, app_trace.py; frames of step 4 — check_app.py), stock1000/stock0 (trace
# of the stock firmware, stock_trace.py, +STOCKD), oscfast (F1-A N-7) and oscfast_mut — the same scenario on the mutant "the OSC decoder
# accepts a fast strobe" (mcb_osc.v: slow = 1), the RESULT: ERRORS verdict is expected (the bench catches the mutant).
set -e
H=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$H/../../.." && pwd)
PY="${PY:-python3}"
# F1.4-A: F1_RDIR — the cycle's own folder: a path or a name under ~/dpos-data/scratch/fpga (default — this folder itself)
case ${F1_RDIR:-} in /*) RB=$F1_RDIR ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga${F1_RDIR:+/$F1_RDIR} ;; esac
OUT="${F1_SIM_OUT:-$ROOT/mcpscope/ref/f1/int/sim}"   # F1-S: the F1-A logs (ref/f1/a/sim) are not overwritten
mkdir -p "$OUT"
L=$RB/f1a-sim-$(date +%s)-$$; S=$L/src   # S — folder of the bench build and the runs
mkdir -p "$S"
trap 'rm -rf "$L"' EXIT
for M in 850 950 1000; do mkdir -p "$S/v$M"; "$PY" "$H/gen_f1.py" "$S/v$M" --msps $M > "$L/vec_$M.json"; done
"$PY" "$H/ldr_trace.py" "$S/ldr_noclk.txt" > "$L/ldr_noclk.json"
"$PY" "$H/ldr_trace.py" "$S/ldr_950.txt" --msps 950 > "$L/ldr_950.json"
"$PY" "$H/app_trace.py" "$S" > "$L/app_trace.txt" || { cat "$L/app_trace.txt"; exit 2; }
"$PY" "$H/stock_trace.py" "$S/stock1000.txt" --t-read 1000 > "$L/stock1000.json"
"$PY" "$H/stock_trace.py" "$S/stock0.txt" --t-read 0 > "$L/stock0.json"
sed 's/^    wire slow = .*$/    wire slow = 1'"'"'b1;   \/\/ MUTANT F1-S: the OSC decoder accepts a fast strobe/' "$ROOT/mcpscope/fpga/mcb_osc.v" > "$S/mcb_osc_mut.v"
grep -q "MUTANT" "$S/mcb_osc_mut.v" || { echo "mutant not applied"; exit 2; }
# F1-S return 1: mutant B-1 — the previous DAC output line (without the "waveform loaded" flag); the previous mcb_osc (f32ff52) for S-1
sed 's/dac_r <= (on_s2 \&\& ld_s\[1\]) ? qm : 14.d8192;.*$/dac_r <= on_s2 ? qm : 14'"'"'d8192;   \/\/ MUTANT B-1/' "$ROOT/mcpscope/fpga/mcb_gen.v" > "$S/mcb_gen_mut.v"
grep -q "MUTANT B-1" "$S/mcb_gen_mut.v" || { echo "mutant B-1 not applied"; exit 2; }
git -C "$ROOT" show f32ff52:mcpscope/fpga/mcb_osc.v > "$S/mcb_osc_f32.v"
# F1.4-A: the previous mcb_out (F1.2-A, main 291a93a — frame start in either half of the input word) — the half scenario must fail
git -C "$ROOT" show 291a93a:mcpscope/fpga/mcb_out.v > "$S/mcb_out_f12.v"
cp "$H/tb_lock_cdc.v" "$S/"
cp "$ROOT"/mcpscope/fpga/*.v "$H/models_f1.v" "$H/tb_f1.v" "$ROOT/mcpscope/tools/c1/sim/cpu_s1.vh" "$ROOT/mcpscope/tools/c1/sim/csi_s1.v" "$S/"
( cd "$S" && sha256sum $(ls *.v *.vh | grep -v -e _mut -e _f32 -e _f12 -e tb_lock_cdc) > SOURCES.sha256 )
cp "$S/SOURCES.sha256" "$OUT/SOURCES.sha256"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
# runs: name | OSC half-period, ps | plus-arguments | vector
RUNS="${*:-vec850 vec950 vec1000 noclk offslow offfast clkchg clkchg850 btn btn_p5 btn_m5 btnclk ldr_noclk ldr_950 frm950 frm1000 frm850 gen app2 app3 app4 app5 stock1000 stock0 oscfast oscfast_mut gen0 gen0_mut lockcdc lockcdc_old half850 half950 half1000 half_old}"
cat > "$L/runs.txt" <<R
vec850 8000 +SCEN=vec +MSPS=850 v850
vec950 8000 +SCEN=vec +MSPS=950 v950
vec1000 8000 +SCEN=vec +MSPS=1000 v1000
noclk 8000 +SCEN=noclk +NOCLK v950
noclk_p5 7619 +SCEN=noclk +NOCLK v950
noclk_m5 8421 +SCEN=noclk +NOCLK v950
offslow 8000 +SCEN=offslow +NOCLK v950
offfast 8000 +SCEN=offfast +MSPS=1000 v1000
clkchg 8000 +SCEN=clkchg +MSPS=950 v950
clkchg850 8421 +SCEN=clkchg +MSPS=850 v850
btn 8000 +SCEN=btn +NOCLK v950
btn_p5 7619 +SCEN=btn +NOCLK v950
btn_m5 8421 +SCEN=btn +NOCLK v950
btnclk 8000 +SCEN=btnclk +MSPS=950 v950
ldr_noclk 8000 +SCEN=ldr +NOCLK ldr_noclk
ldr_950 8000 +SCEN=ldr +MSPS=950 ldr_950
frm850 8000 +SCEN=frm +MSPS=850 v850
frm950 8000 +SCEN=frm +MSPS=950 v950
frm1000 8000 +SCEN=frm +MSPS=1000 v1000
gen 8000 +SCEN=gen +MSPS=950 v950
app2 8000 +SCEN=ldr +MSPS=950 app2
app3 8000 +SCEN=ldr +MSPS=950 app3
app4 8000 +SCEN=ldr +MSPS=950 app4
app5 8000 +SCEN=ldr +MSPS=950 app5
stock1000 8000 +SCEN=ldr +STOCKD stock1000
stock0 8000 +SCEN=ldr +STOCKD stock0
oscfast 8000 +SCEN=oscfast +NOCLK v950
oscfast_mut mut +SCEN=oscfast +NOCLK v950
gen0 8000 +SCEN=gen0 +MSPS=950 v950
gen0_mut gmut +SCEN=gen0 +MSPS=950 v950
lockcdc lk +SCEN=x +X v950
lockcdc_old lkold +SCEN=x +X v950
half850 8000 +SCEN=half +MSPS=850 v850
half950 8000 +SCEN=half +MSPS=950 v950
half1000 8000 +SCEN=half +MSPS=1000 v1000
half_old f12 +SCEN=half +MSPS=950 v950
R
( cd "$S" && "$IV/iverilog" -g2012 -DOSC_HALF=8000 -I . -o tb_mut.vvp -s tb models_f1.v \
    mcb_base.v mcb_bus.v mcb_osc_mut.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v osnova.v csi_s1.v tb_f1.v 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
( cd "$S" && "$IV/iverilog" -g2012 -DOSC_HALF=8000 -I . -o tb_gmut.vvp -s tb models_f1.v \
    mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen_mut.v s9_ana.v osnova.v csi_s1.v tb_f1.v 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
( cd "$S" && "$IV/iverilog" -g2012 -DOSC_HALF=8000 -I . -DOUT_FLAT -o tb_f12.vvp -s tb models_f1.v \
    mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out_f12.v mcb_gen.v s9_ana.v osnova.v csi_s1.v tb_f1.v 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
( cd "$S" && "$IV/iverilog" -g2012 -o tb_lk.vvp tb_lock_cdc.v mcb_osc.v && "$IV/iverilog" -g2012 -o tb_lkold.vvp tb_lock_cdc.v mcb_osc_f32.v )
for HALF in 8000 7619 8421; do
  ( cd "$S" && "$IV/iverilog" -g2012 -DOSC_HALF=$HALF -I . -o tb_$HALF.vvp -s tb models_f1.v \
      mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v osnova.v csi_s1.v tb_f1.v 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
done
for R in $RUNS; do
  line=$(grep "^$R " "$L/runs.txt") || { echo "no run $R"; exit 2; }
  set -- $line; NAME=$1; HALF=$2; A1=$3; A2=$4; V=$5
  case $V in ldr_*|app*|stock*) PREP="cp ../$V.txt ldr_trace.txt";; *) PREP="cp ../$V/*.hex .";; esac
  echo "$NAME $HALF $A1 $A2 $PREP"
done > "$S/plan.txt"
( cd "$S" && cat plan.txt | xargs -P 8 -L 1 sh -c "mkdir -p r_\$0 && cd r_\$0 && \$4 \$5 \$6 2>/dev/null; \
    timeout 5400 '$IV/vvp' -n ../tb_\$1.vvp \$2 \$3 > log.txt 2>&1; echo done \$0" )
rc=0
for R in $RUNS; do
  cp "$S/r_$R/log.txt" "$OUT/sim_$R.log" || true
  for f in csi_frm.txt csi_ts.txt; do cp "$S/r_$R/$f" "$OUT/${R}_$f" 2>/dev/null || true; done
  # verdict lines of tb_f1.v / tb_lock_cdc.v; radio/common/fpga/sim/top/run_top.sh parses the same lines of tb_f1.v
  r=$(grep -E 'RESULT' "$OUT/sim_$R.log" | tail -1)
  echo "== $R: ${r:-NO VERDICT LINE}"
  case "$R:$r" in oscfast_mut:*ERRORS*|gen0_mut:*ERRORS*|lockcdc_old:*ERRORS*|half_old:*ERRORS*) echo "   mutant / previous RTL caught (as it should be)";;
      oscfast_mut:*|gen0_mut:*|lockcdc_old:*|half_old:*) rc=1; echo "   MUTANT NOT CAUGHT";;
      *:*PASS*) ;; *) rc=1; grep -v '^\[t = ' "$OUT/sim_$R.log" | head -15;; esac
  case $R in app4) "$PY" "$H/check_app.py" "$OUT/${R}_csi_frm.txt" > "$OUT/check_$R.txt" 2>&1 \
      && echo "   frames $R: $(tail -1 "$OUT/check_$R.txt")" || { echo "   frames $R: INVALID"; tail -5 "$OUT/check_$R.txt"; rc=1; };; esac
  case $R in frm*) M=${R#frm}; "$PY" "$H/check_frames.py" "$OUT/${R}_csi_frm.txt" "$OUT/${R}_csi_ts.txt" > "$OUT/check_$R.txt" 2>&1 \
      && echo "   frames $R: $(tail -1 "$OUT/check_$R.txt")" || { echo "   frames $R: MISMATCH"; tail -5 "$OUT/check_$R.txt"; rc=1; };; esac
done
cp "$L"/vec_950.json "$OUT/vec_info.json"; cp "$L"/ldr_noclk.json "$L"/ldr_950.json "$OUT/"
cp "$L"/src/app*.json "$L"/app_trace.txt "$L"/stock*.json "$OUT/" 2>/dev/null || true
# vvp processes of this run — by the working folder (vvp runs via ld-linux: pgrep -a vvp does not see it, No. 235)
n=0; for p in $(pgrep -f 'libexec/vvp'); do case $(readlink /proc/$p/cwd 2>/dev/null) in "$L"/*) n=$((n+1));; esac; done
[ $n = 0 ] && echo 'no vvp processes of this run' || { echo "vvp processes of this run: $n"; rc=1; }
rm -rf "$L"; [ -e "$L" ] && echo 'run folder remains' || echo 'run folder deleted'
exit $rc
