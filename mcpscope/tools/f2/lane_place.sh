#!/bin/sh
# P-6 Z2: lane position bench tb_lane_place.v (iverilog oss-cad-suite + Gowin prim_sim.v, on this machine). The new mcb_rx/mcb_word of the working
# copy (patterns from fast/fast.v) against the previous ones (commit $OLD, default fc48abcf — main before P-6 Z2, patterns 0xF2F9).
#   sh lane_place.sh [OUTPUT_FOLDER]   -> lane_place.log; exit 0 — "new" has "RESULT: OK" at all clocks, every mutant has "MISMATCH".
# Mutants (must fail): old — the previous mcb_rx/mcb_word with the previous patterns (at 4/4 lane 6 shares a position with lane 2: M2);
# mrx — new mcb_rx with the previous duty expression (3/5 = p3 & pe); mword — new mcb_word with a duty-dependent shift (dsh).
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); OLD=${OLD:-fc48abcf}
OUT=${1:-${DPOS_DATA:-$HOME/dpos-data}/scratch/p6/lane_place}; mkdir -p "$OUT"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}; P=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
L=$(mktemp -d "${DPOS_DATA:-$HOME/dpos-data}/scratch/p6/lp.XXXXXX"); trap 'rm -rf "$L"' EXIT INT TERM
F=$ROOT/mcpscope/fpga
cp "$H/tb_lane_place.v" "$F/mcb_rx.v" "$F/mcb_word.v" "$L/"
git -C "$ROOT" show $OLD:mcpscope/fpga/mcb_rx.v | sed 's/^module mcb_rx #(/module mcb_rx_old #(/' > "$L/rx_old.v"
git -C "$ROOT" show $OLD:mcpscope/fpga/mcb_word.v | sed 's/^module mcb_word #(/module mcb_word_old #(/' > "$L/word_old.v"
grep -q "^module mcb_rx_old" "$L/rx_old.v" && grep -q "^module mcb_word_old" "$L/word_old.v" || { echo "previous modules not renamed"; exit 2; }
PAT=$(grep -oE "\.CLK_PAT\(\{[^}]*\}\)" "$F/fast/fast.v" | sed -E 's/^\.CLK_PAT\((.*)\)$/\1/')
[ -n "$PAT" ] || { echo "CLK_PAT not found in fast.v"; exit 2; }
sed "s/clk_duty == 2'd1 ? (p3 | pe) : clk_duty == 2'd2 ? (p3 \& pl) : p3/clk_duty == 2'd1 ? (p3 | pl) : clk_duty == 2'd2 ? (p3 \& pe) : p3 \/* MUTANT *\//" \
    "$L/mcb_rx.v" > "$L/mcb_rx_m.v"
sed "s/wire \[2:0\] sh = 3'd0 - rot;/wire [2:0] sh = (duty == 2'd1 ? 3'd7 : duty == 2'd2 ? 3'd1 : 3'd0) - rot; \/* MUTANT *\//" "$L/mcb_word.v" > "$L/mcb_word_m.v"
grep -q MUTANT "$L/mcb_rx_m.v" && grep -q MUTANT "$L/mcb_word_m.v" || { echo "mutant not inserted"; exit 2; }
( cd "$L" && sha256sum *.v > SOURCES.sha256; sha256sum "$P" > PRIM.sha256; echo "OLD=$OLD PAT=$PAT" > PAT.txt )
cp "$L/SOURCES.sha256" "$L/PRIM.sha256" "$L/PAT.txt" "$OUT/"
D="-DPAT_V=$PAT"
cc() { $IV/iverilog -g2012 -o "$L/$1.vvp" -s tb_lane_place "$D" $2 "$P" "$L/rx_old.v" "$L/word_old.v" $3 "$L/tb_lane_place.v" 2>&1 \
       | grep -a -v -i 'warn\|sorry\|timescale\|implicitly\|never used\|\$finish' || true; }
cc new "" "$L/mcb_rx.v $L/mcb_word.v"
cc old -DOLD_ONLY "$L/mcb_rx.v $L/mcb_word.v"
cc mrx "" "$L/mcb_rx_m.v $L/mcb_word.v"
cc mword "" "$L/mcb_rx.v $L/mcb_word_m.v"
: > "$OUT/lane_place.log"
for v in new old mrx mword; do for t in 8000 8421 9412 10000; do      # 16 runs in parallel (each into its own file)
    ( cd "$L" && timeout 900 $IV/vvp -n $v.vvp +T=$t 2>&1 | grep -a -v '^VCD' > "$L/r_${v}_$t.txt" ) &
done; done
wait
for v in new old mrx mword; do for t in 8000 8421 9412 10000; do
    { echo "== $v T $t"; cat "$L/r_${v}_$t.txt"; } >> "$OUT/lane_place.log"
done; done
grep -a "== \|RESULT" "$OUT/lane_place.log"
ok=1
for t in 8000 8421 9412 10000; do
    [ "$(awk -v h="== new T $t" '$0==h{f=1;next} /^== /{f=0} f&&/RESULT: OK/' "$OUT/lane_place.log")" ] || ok=0
    for m in old mrx mword; do
        [ "$(awk -v h="== $m T $t" '$0==h{f=1;next} /^== /{f=0} f&&/RESULT: MISMATCH/' "$OUT/lane_place.log")" ] || ok=0
    done
done
[ $ok = 1 ] && echo "POSITION BENCH: VALID (new correct, mutants caught)" || { echo "POSITION BENCH: NOT VALID"; exit 1; }
