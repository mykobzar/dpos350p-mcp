#!/bin/sh
# K1-A (No. 305): tb_out_eq.v (iverilog oss-cad-suite, on this machine) — mcb_out of the working copy against mcb_out of commit $OLD (default
# 9f90107 — OSNOVA F1.4) cycle by cycle. Runs: FRM 0 and 1 × m3s clock as in the FPGA design (ASYNC 0) and its own (ASYNC 1) × seeds 1…$NS
# (default 4), $US us each (default 3000). Exit 0 — "RESULT: OK" everywhere.
#   MUT=1…4 — a mutant of the new module, the bench must catch it (exit 0 — "ERRORS" in all runs): 1 — difference x3 with a step from rg3 instead of
#   rg4; 2 — the "counter" copy in PCLK changes not on the matching edge (ec inverted); 3 — the "0x55" copy catches a write to
#   0x0A00 instead of 0x0A07; 4 — weh is not cleared at the end of the header; K1-B (FRM 1 only — changes for FRM ≠ 0): 5 — selection of the byte
#   of the private-part frame by sf instead of sa_s (one cycle back; F2-Z — stage B); 6 — (F2-T4) step of the pointers rg2…rg4 without il. Mutant 1
#   with FRM ≠ 0 — in rga (stage 1), with FRM = 0 — in rgs. A stage 1 step (st) without il is not caught by this bench (it needs a read line ending
#   with 1…4 bytes in the FIFO and a stalled write) — it is caught by tools/f2/cdc_sim.sh with OLD and LG; bit 2 of the stage 1 address at il = 0, q = 4 —
#   the state is unreachable (at il = 0 rp is a multiple of 16 — check IL0_RP_NOT_16 in mcb_out.v).
#   OE_RDIR — working folder: a path or a name under ~/dpos-data/scratch/fpga (default mcpscope-k1a); threads — $J (default 8).
#   Move-B (2026-12-09): the run is on this machine (previously on ROG over ssh); the bench is built right in the working folder out_eq_<pid>.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); OLD=${OLD:-9f90107}
NS=${NS:-4}; US=${US:-3000}; J=${J:-8}
RB=${OE_RDIR:-mcpscope-k1a}; case $RB in /*) ;; *) RB=${DPOS_DATA:-$HOME/dpos-data}/scratch/fpga/$RB ;; esac
L=$RB/out_eq_$$; rm -rf "$L"; mkdir -p "$L"
# on any exit (and interruption) — stop our own processes (by the working folder) and remove the folder
trap 'for p in $(pgrep -u "$(id -u)"); do [ "$(readlink /proc/$p/cwd 2>/dev/null)" = "$L" ] && kill $p; done; rm -rf "$L"' EXIT INT TERM
git -C "$ROOT" show $OLD:mcpscope/fpga/mcb_out.v | sed -e 's/^module mcb_out /module mcb_out_old /' -e 's/^module mcb_fifo /module mcb_fifo_old /' \
    -e 's/^    mcb_fifo ff(/    mcb_fifo_old ff(/' > "$L/out_old.v"
grep -q "mcb_fifo_old ff(" "$L/out_old.v" || { echo "previous module not renamed"; exit 2; }
# F2-Z: with FRM ≠ 0 the new mcb_out writes the FIFO LAT PCLK cycles later (stages at the FIFO input, default 2). Comparison — with the previous
# module whose own FIFO input (on, we, din, fls — wclk clock) passes through the same LAT registers (wrapper mcb_fifo_old_lat):
# "new = previous + LAT registers at the FIFO input" cycle by cycle. With FRM = 0 the wrapper has no registers (the comparison as before). LAT=0 — as before F2-Z.
LAT=${LAT:-2}
sed -i "s/^    mcb_fifo_old ff(/    mcb_fifo_old_lat #(.LAT(FRM != 0 ? $LAT : 0)) ff(/" "$L/out_old.v"
grep -q "mcb_fifo_old_lat #" "$L/out_old.v" || { echo "FIFO wrapper not applied"; exit 2; }
cat >> "$L/out_old.v" <<'W'
module mcb_fifo_old_lat #(parameter integer LAT = 0) (input wclk, input on, input we, input [7:0] din, input rclk, input [12:0] fl,
        input fls, input sel_a, input asel, input [7:0] alt_m, input [7:0] alt_o, output ck, output hs1, output vs1, output [7:0] d1);
    reg [10:0] dl [0:3]; integer i;
    initial for (i = 0; i < 4; i = i + 1) dl[i] = 0;
    always @(posedge wclk) begin dl[0] <= {on, we, fls, din}; for (i = 1; i < 4; i = i + 1) dl[i] <= dl[i - 1]; end
    wire [10:0] x = LAT == 0 ? {on, we, fls, din} : dl[LAT == 0 ? 0 : LAT - 1];
    wire v1 = f.v1;                      // tb_out_eq.v counts bytes by o.ff.v1
    mcb_fifo_old f(.wclk(wclk), .on(x[10]), .we(x[9]), .din(x[7:0]), .rclk(rclk), .fl(fl), .fls(x[8]), .sel_a(sel_a), .asel(asel),
        .alt_m(alt_m), .alt_o(alt_o), .ck(ck), .hs1(hs1), .vs1(vs1), .d1(d1));
endmodule
W
cp "$ROOT/mcpscope/fpga/mcb_out.v" "$L/out_new.v"
FRMS="0 1"
case "$MUT" in
  "") ;;
  1) sed -i -e 's/rgs = {rg4, rg3, rg2, rgn};/rgs = {rg3, rg3, rg2, rgn};   \/\/ MUTANT/' \
           -e 's/rga = {rg4, rg3, rg2, rgn, rg};/rga = {rg3, rg3, rg2, rgn, rg};   \/\/ MUTANT/' "$L/out_new.v";;   # F2-T4: and rga (FRM ≠ 0)
  2) sed -i 's/wire ec = ~(w10\[0\] ^ wq1);/wire ec = w10[0] ^ wq1;   \/\/ MUTANT/' "$L/out_new.v";;
  3) sed -i 's/wq07 <= wr \& a07;/wq07 <= wr \& a00;   \/\/ MUTANT/' "$L/out_new.v";;
  5) sed -i 's/sb_d <= sa_s ? sa_f : sa_w ? sa_h : sa_d;/sb_d <= sf ? sa_f : sa_w ? sa_h : sa_d;   \/\/ MUTANT/' "$L/out_new.v"; FRMS=1;;   # F2-Z: selection by sf instead of sa_s (one cycle back)
  6) sed -i 's/assign stq = i \& n; assign pq_n = n;/assign stq = n; assign pq_n = n;   \/\/ MUTANT/' "$L/out_new.v"; FRMS=1;;   # F2-T4: step rg2…rg4 without il (the previous stpn at FRM ≠ 0 is not used)
  4) sed -i 's/s_data <= 1.b1; weh <= 1.b0; end end/s_data <= 1'"'"'b1; \/* MUTANT *\/ end end/' "$L/out_new.v";;
  *) echo "MUT: 1…6"; exit 2;;
esac
[ -z "$MUT" ] || grep -q MUTANT "$L/out_new.v" || { echo "mutant not applied"; exit 2; }
{ echo '`timescale 1ps/1ps'; sed -n '/^`ifndef IODELAY_STEP_PS/,/^`endif/p' "$H/models_f1.v"; sed -n '/^module IODELAY/,/^endmodule/p' "$H/models_f1.v";
  sed -n '/^module LUT4/,/^endmodule/p; /^module MUX2_LUT5/p; /^module MUX2_LUT6/p' "$H/models_f1.v"; } > "$L/iodelay.v"   # F2-T: mcb_out primitives (FRM ≠ 0)
cp "$H/tb_out_eq.v" "$L/"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
( set +e; cd "$L" && for f in 0 1; do "$IV/iverilog" -g2012 -DFRM=$f -o t$f.vvp tb_out_eq.v out_new.v out_old.v iodelay.v || exit 3; done && \
  for f in $FRMS; do for a in 0 1; do s=1; while [ $s -le $NS ]; do echo $f $a $s; s=$((s+1)); done; done; done | \
  xargs -P $J -L 1 sh -c "'$IV/vvp' -n t\$0.vvp +SEED=\$2 +ASYNC=\$1 +US=$US > r_\$0_\$1_\$2.txt 2>&1"; \
  for f in r_*.txt; do echo "$f: $(grep -E 'SEED|compared|RESULT' $f | tr '\n' ' ')"; done; grep -h DIFFERENCE r_*.txt | head -12 ) | tee "$L/out.txt"
N=$(grep -c "RESULT: OK" "$L/out.txt" || true); E=$(grep -c "RESULT: ERRORS" "$L/out.txt" || true); A=$((2 * NS * $(echo $FRMS | wc -w)))
echo "OK runs: $N of $A; with errors: $E"
if [ -n "$MUT" ]; then [ "$E" = "$A" ]; else [ "$N" = "$A" ]; fi
