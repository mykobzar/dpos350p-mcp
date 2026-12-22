#!/bin/sh
# F1.2-B: S1 test simulation with timings — IODELAY model per UG289 (models_f1.v) and CSI receive with setup/hold and the difference
# of the PE0 paths against data (csi_tm.v). One command:
#   sh mcpscope/tools/f1/run_tm.sh [--full | --coarse [N] [--msps F]] [run…]    → exit 0 — all check_tm.py expectations are met
# Modes (2026-11-30): the model with timings — for screening with step 4–8 and one frequency, the full sweep — once
# on the final build:
#   --full (default)       full sweep: all positions, three frequencies, 8 runs; ≈ 1.5 h on 16 cores (F1.2-B)
#   --coarse [N]           COARSE mode for screening: sweep and position step N = 4…8 (default 8) instead of 1 and one frequency
#                          (--msps F: 850 / 950 / 1000, default 850); udu runs — only at this frequency. The result is only
#                          "the FPGA design is not rejected", it does not replace the full run on the final build; the output, check.txt and MODE.txt
#                          say "COARSE"; logs by default go to ~/dpos-data/scratch/mcpscope/F13/tm-coarse (not to ref/f12/b/sim)
# Variables: FPGA_DIR — the FPGA design (default mcpscope/fpga; for the F1.2-A design — its folder), CSI_X — path difference, ps
# (default 2600 🟡), CSI_TSU, CSI_TH — setup/hold, ps (200/442 🟡), STEP — IODELAY step, ps (30, UG289),
# OUT — where logs and tables go (default mcpscope/ref/f12/b/sim), EXPECT — expectations for another FPGA design (fixed: Ts-18 passes),
# DEVICE_LOG — the device log of step (4) of F1.1 for check_tm.py --device (required; the device run data are not in the public copy).
# Runs (default all):
#   win_f11      FPGA design as is, X = CSI_X: the sequence of step (4) of F1.1 — must reproduce the device log, Ts-18 fails
#   win_f11_x0   FPGA design as is, X = 0: first pass — a clean wide window; Ts-18 fails only because of the step sign
#   win_fix_x0   mutant "PE0 step sign per UG289" (copy of mcb_rx.v, sed), X = 0: Ts-18 passes (the model does not "always fail")
#   win_fix_x    the same mutant, X = CSI_X: Ts-18 fails — the window is at the edge (problem 2 of the analysis separately from problem 1)
#   udu850, udu950, udu1000   FPGA design as is, X = CSI_X: "up-down-up" one step at a time
#   udu850_fix   sign mutant, X = CSI_X: the up and down passes match
# The FPGA design (mcpscope/fpga) is not changed: the mutant is in the working folder. Working folder — <RWORK>/tm-<time>-<pid> (RWORK — a path or a name under
# ~/dpos-data/scratch/fpga, default mcpscope-f12/b); the bench is built right in it, at the end it is deleted; the vvp processes
# of this run are checked. Move-B (2026-12-09): everything on this machine (previously on ROG over ssh, ~/fpga-work/mcpscope-f12/b).
set -e
: "${DEVICE_LOG:?set DEVICE_LOG to the device log of step (4) of F1.1 (step8a_f1step4.log)}"
MODE=full; CSTEP=8; CMSPS=850; GIVEN_MSPS=0
while [ $# -gt 0 ]; do
  case $1 in
    --full) MODE=full;;
    --coarse) MODE=coarse; case ${2:-} in [4-8]) CSTEP=$2; shift;; [0-9]*) echo "--coarse: step 4…8" >&2; exit 2;; esac;;
    --msps) CMSPS=${2:-}; GIVEN_MSPS=1; shift;;
    -*) echo "unknown option: $1" >&2; exit 2;;
    *) break;;
  esac
  shift
done
[ $GIVEN_MSPS = 1 ] && [ $MODE != coarse ] && { echo "--msps (and the step) — only together with --coarse; the full mode runs at three frequencies" >&2; exit 2; }
case $CMSPS in 850|950|1000) ;; *) echo "--msps: 850, 950 or 1000" >&2; exit 2;; esac
H=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$H/../../.." && pwd)
PY="${PY:-python3}"
[ -x "$PY" ] || PY=python3
FPGA_DIR="${FPGA_DIR:-$ROOT/mcpscope/fpga}"
X="${CSI_X:-2600}"; TSU="${CSI_TSU:-200}"; TH="${CSI_TH:-442}"; STEP="${STEP:-30}"
TAG="tm-$(date +%s)-$$"
RB=${RWORK:-mcpscope-f12/b}; case $RB in /*) ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/$RB ;; esac
if [ $MODE = coarse ]; then
  OUT="${OUT:-${DPOS_DATA:-$HOME/dpos-data}/scratch/mcpscope/F13/tm-coarse}"
  case $(realpath -m "$OUT") in "$ROOT"/mcpscope/ref|"$ROOT"/mcpscope/ref/*)
    echo "coarse mode does not write to mcpscope/ref/ (full results are there): OUT=$OUT" >&2; exit 2;; esac
  MODE_TXT="COARSE mode: step $CSTEP, one frequency $CMSPS, not a full sweep — screening only"
else
  OUT="${OUT:-$ROOT/mcpscope/ref/f12/b/sim}"
  MODE_TXT="full sweep: all positions, three frequencies"
fi
echo "MODE: $MODE_TXT"
mkdir -p "$OUT"
L=$RB/$TAG; RD=$L/src   # RD — folder of the bench build and the runs
mkdir -p "$RD"
trap 'rm -rf "$L"' EXIT
cp "$FPGA_DIR"/*.v "$H/models_f1.v" "$H/tb_f1.v" "$H/csi_tm.v" "$ROOT/mcpscope/tools/c1/sim/cpu_s1.vh" "$ROOT/mcpscope/tools/c1/sim/csi_s1.v" "$RD/"
# mutant: SETN of the PE0 line = not "later" (UG289 sign) — only for negative control and for separating problems 1 and 2
sed 's/pk_dir <= cur\[4\];/pk_dir <= ~cur[4]; \/* MUTANT F1.2-B: UG289 sign *\//' "$RD/mcb_rx.v" > "$RD/mcb_rx_fix.v"
if grep -q "MUTANT F1.2-B" "$RD/mcb_rx_fix.v"; then HAVE_FIX=1; else HAVE_FIX=0; echo "sign mutant not applied (different FPGA design) — *_fix runs are skipped"; fi
( cd "$RD" && sha256sum $(ls *.v *.vh | grep -v _fix) > SOURCES.sha256 )
cp "$RD/SOURCES.sha256" "$OUT/SOURCES.sha256"
echo "X=$X TSU=$TSU TH=$TH STEP=$STEP FPGA_DIR=$FPGA_DIR" > "$OUT/PARAMS.txt"
echo "$MODE_TXT" > "$OUT/MODE.txt"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
SRC="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_word.v mcb_out.v mcb_gen.v s9_ana.v osnova.v csi_s1.v csi_tm.v tb_f1.v"
( cd "$RD" && "$IV/iverilog" -g2012 -DOSC_HALF=8000 -DIODELAY_STEP_PS=$STEP -DCSI_TM -I . -o tb.vvp -s tb models_f1.v mcb_rx.v $SRC 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
[ $HAVE_FIX = 1 ] && ( cd "$RD" && "$IV/iverilog" -g2012 -DOSC_HALF=8000 -DIODELAY_STEP_PS=$STEP -DCSI_TM -I . -o tb_fix.vvp -s tb models_f1.v mcb_rx_fix.v $SRC 2>&1 | grep -v -E 'sorry|timescale' | head -30 )
A="+CSI_TSU_PS=$TSU +CSI_TH_PS=$TH"
cat > "$L/runs.txt" <<R
win_f11 tb +SCEN=win +MSPS=850 +CSI_X_PS=$X
win_f11_x0 tb +SCEN=win +MSPS=850 +CSI_X_PS=0
win_fix_x0 tb_fix +SCEN=win +MSPS=850 +CSI_X_PS=0
win_fix_x tb_fix +SCEN=win +MSPS=850 +CSI_X_PS=$X
udu850 tb +SCEN=udu +MSPS=850 +CSI_X_PS=$X
udu950 tb +SCEN=udu +MSPS=950 +CSI_X_PS=$X
udu1000 tb +SCEN=udu +MSPS=1000 +CSI_X_PS=$X
udu850_fix tb_fix +SCEN=udu +MSPS=850 +CSI_X_PS=$X
udu950_fix tb_fix +SCEN=udu +MSPS=950 +CSI_X_PS=$X
udu1000_fix tb_fix +SCEN=udu +MSPS=1000 +CSI_X_PS=$X
R
if [ $MODE = coarse ]; then
  # coarse: step and frequency parameters go into each plan line (win: sweep and inside the window with step N, one frequency; udu: positions every N)
  A="$A +SWSTEP=$CSTEP +DSTEP=$CSTEP +ONLY=$CMSPS"
  DEF="win_f11 win_f11_x0 win_fix_x0 win_fix_x udu$CMSPS udu${CMSPS}_fix"
else
  DEF="win_f11 win_f11_x0 win_fix_x0 win_fix_x udu850 udu950 udu1000 udu850_fix"
fi
RUNS="${*:-$DEF}"
for R in $RUNS; do
  line=$(grep "^$R " "$L/runs.txt") || { echo "no run $R"; exit 2; }
  case $R in *_fix*) [ $HAVE_FIX = 1 ] || continue;; esac
  echo "$line $A"
done > "$L/plan.txt"
( cd "$RD" && cat ../plan.txt | xargs -P 8 -L 1 sh -c "mkdir -p r_\$0 && cd r_\$0 && \
    timeout 7200 '$IV/vvp' -n ../\$1.vvp \$2 \$3 \$4 \$5 \$6 \$7 \$8 \$9 > log.txt 2>&1; echo done \$0" )
for R in $(cut -d' ' -f1 "$L/plan.txt"); do
  cp "$RD/r_$R/log.txt" "$OUT/sim_$R.log" || true
  cp "$RD/r_$R/tm_table.txt" "$OUT/${R}_table.txt" 2>/dev/null || true
done
# vvp processes of this run — by the working folder (vvp runs via ld-linux: pgrep -a vvp does not see it)
n=0; for p in $(pgrep -f 'libexec/vvp'); do case $(readlink /proc/$p/cwd 2>/dev/null) in "$L"/*) n=$((n+1));; esac; done
[ $n = 0 ] && echo 'no vvp processes of this run' || echo "vvp processes of this run: $n"
rm -rf "$RD"; [ -e "$RD" ] && echo 'run folder remains' || echo 'run folder deleted'
rc=0
CK=""; [ $MODE = coarse ] && CK="--coarse $CSTEP --msps $CMSPS"
{ echo "MODE: $MODE_TXT"; "$PY" "$H/check_tm.py" "$OUT" $CK --device "$DEVICE_LOG" --expect "${EXPECT:-f11}" \
    $(cut -d' ' -f1 "$L/plan.txt"); } > "$OUT/check.txt" 2>&1 || rc=1
cat "$OUT/check.txt"
exit $rc
