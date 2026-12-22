#!/bin/sh
# F1.4-A: step sign of the data lines (0x0103) and of the ADC clock (0x0104, bit 3 = 0) and the limits 0x0110+L / 0x0118+L (tb_lane_dir.v), iverilog on this machine.
# F1.4-B: values after load — from the build (osnova.v: DAT_DLY, CLK_DLY → ldir_par.v); the bench compares the line and the counter with them.
#   sh mcpscope/tools/f1/lane_dir.sh [output]   → 0 if:
#     new   — the current mcb_rx with the osnova.v values                — "RESULT: OK";
#     def   — the current mcb_rx with the module defaults (DAT_DLY = 0)   — "RESULT: OK";
#     f12   — mcb_rx main 291a93a (F1.2-A, sign opposite to UG289)       — "RESULT: ERRORS";
#     p0mut — the current mcb_rx, counter 0x0110+L after load 0 (mutant F1.4-B) — "RESULT: ERRORS" only with DAT_DLY ≠ 0;
#             with DAT_DLY = 0 (a build without device values) it is indistinguishable — the check is skipped.
# Working folder — under LD_RDIR (a path or a name under ~/dpos-data/scratch/fpga; by default this folder itself), temporary, deleted.
# Move-B (2026-12-09): the run is on this machine (previously on ROG over ssh), the bench is built right in the working folder.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd)
OUT=${1:-/dev/stdout}
case ${LD_RDIR:-} in /*) RB=$LD_RDIR ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga${LD_RDIR:+/$LD_RDIR} ;; esac
L=$RB/f14a-ldir-$(date +%s)-$$; mkdir -p "$L"; trap 'rm -rf "$L"' EXIT
cp "$ROOT/mcpscope/fpga/mcb_rx.v" "$H/tb_lane_dir.v" "$H/models_f1.v" "$L/"
git -C "$ROOT" show 291a93a:mcpscope/fpga/mcb_rx.v > "$L/mcb_rx_f12.v"
DAT=$(sed -n "s/^ *\.DAT_DLY(\({[^}]*}\)).*/\1/p" "$ROOT/mcpscope/fpga/osnova.v")
CLK=$(sed -n "s/^ *\.CLK_DLY(\({[^}]*}\)).*/\1/p" "$ROOT/mcpscope/fpga/osnova.v")
# osnova.v does not set DAT_DLY — the build has the mcb_base/mcb_rx default (0 for all lanes); osnova.v always sets CLK_DLY
[ -n "$DAT" ] || DAT="{8{7'd0}}"
[ -n "$CLK" ] || { echo "no CLK_DLY in osnova.v"; exit 2; }
printf '`define LD_DAT %s\n`define LD_CLK %s\n' "$DAT" "$CLK" > "$L/ldir_par.v"
sed 's/pos_d\[i\] = DAT_DLY\[7\*i +: 7\];/pos_d[i] = 7'"'"'d0; \/* MUTANT F1.4-B *\//' "$L/mcb_rx.v" > "$L/mcb_rx_p0.v"
grep -q "MUTANT F1.4-B" "$L/mcb_rx_p0.v" || { echo "mutant p0mut not applied"; exit 2; }
echo "osnova.v: DAT_DLY = $DAT; CLK_DLY = $CLK" > "$L/out.txt"
( set +e; cd "$L" && IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}; for v in new def f12 p0mut; do f=mcb_rx.v; p=ldir_par.v; \
  [ $v = f12 ] && f=mcb_rx_f12.v; [ $v = p0mut ] && f=mcb_rx_p0.v; [ $v = def ] && p=; \
  "$IV/iverilog" -g2012 -o t_$v.vvp -s tb_lane_dir $p models_f1.v $f tb_lane_dir.v 2>&1 | grep -a -v -i 'sorry\|timescale'; \
  echo "== $v ($f${p:+ + $p})"; "$IV/vvp" -n t_$v.vvp | grep -a -v finish; done ) >> "$L/out.txt"
cat "$L/out.txt" > "$OUT"
sec() { sed -n "/^== $1 /,/^== /p" "$L/out.txt"; }
[ "$(sec new | grep -c 'RESULT: OK')" = 1 ] && [ "$(sec def | grep -c 'RESULT: OK')" = 1 ] && \
[ "$(sec f12 | grep -c 'RESULT: ERRORS')" = 1 ] && { [ "$DAT" = "{8{7'd0}}" ] || [ "$(sec p0mut | grep -c 'RESULT: ERRORS')" = 1 ]; }
