#!/bin/sh
# F1.4-B: setting the edge and the data line of the lanes on the fly (tb_lane_set.v) — iverilog on this machine, IODELAY step 29 ps (measured on the device).
#   sh mcpscope/tools/f1/lane_set.sh [output]  → 0 if the current mcb_rx gives "RESULT: OK" and the mutant "edge 0x0100 has no effect"
#   (al = q0 always) gives "RESULT: ERRORS". Working folder — under LS_RDIR (a path or a name under
#   ~/dpos-data/scratch/fpga; by default this folder itself), temporary, deleted. Move-B (2026-12-09): previously on ROG over ssh.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd)
OUT=${1:-/dev/stdout}
case ${LS_RDIR:-} in /*) RB=$LS_RDIR ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga${LS_RDIR:+/$LS_RDIR} ;; esac
L=$RB/f14b-lset-$(date +%s)-$$; mkdir -p "$L"; trap 'rm -rf "$L"' EXIT
cp "$ROOT/mcpscope/fpga/mcb_rx.v" "$H/tb_lane_set.v" "$H/models_f1.v" "$L/"
sed 's/assign al\[g\] = dat_edge\[g\/8\] ? q1\[g\] : q0\[g\];/assign al[g] = q0[g]; \/* MUTANT F1.4-B *\//' "$L/mcb_rx.v" > "$L/mcb_rx_e0.v"
grep -q "MUTANT F1.4-B" "$L/mcb_rx_e0.v" || { echo "mutant not applied"; exit 2; }
( set +e; cd "$L" && IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}; for v in new e0mut; do f=mcb_rx.v; [ $v = e0mut ] && f=mcb_rx_e0.v; \
  "$IV/iverilog" -g2012 -DIODELAY_STEP_PS=29 -o t_$v.vvp -s tb_lane_set models_f1.v $f tb_lane_set.v 2>&1 | grep -a -v -i 'timescale'; \
  echo "### $v ($f)"; timeout 900 "$IV/vvp" -n t_$v.vvp | grep -a -v finish; done ) > "$L/out.txt"
cat "$L/out.txt" > "$OUT"
sec() { sed -n "/^### $1 /,/^### /p" "$L/out.txt"; }
[ "$(sec new | grep -c 'RESULT: OK')" = 1 ] && [ "$(sec e0mut | grep -c 'RESULT: ERRORS')" = 1 ]
