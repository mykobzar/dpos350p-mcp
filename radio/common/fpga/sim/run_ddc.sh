#!/bin/sh
# fnirsi-fm R3-a: rad_ddc testbench against the model vectors bit for bit (PC only, iverilog/vvp from oss-cad-suite).
#   sh radio/common/fpga/sim/run_ddc.sh        → exit 0: all sets correct and all mutants caught
# What it does (working dir from mktemp, removed afterwards; logs in sim/out/):
#   1. table: gen_lut.py into a temp dir and comparison with rad/rad_lut_init.vh, rad/rad_lut.hex (not stale);
#   2. sets P = 8 (common/model/vectors: fm, dab, edge0…edge3) — with the DPX9B table from Gowin prim_sim.v (the real
#      INIT_RAM layout) and with the behavioural model (`RAD_LUT_BEH`);
#   3. sets P = 16 (gen_p16.py — same reference, into a temp dir);
#   4. mutants (sed on the MUTn marks in rad_ddc.v → a copy in the temp dir; the source is not changed): each must fail
#      on at least one P = 8 set.
set -e
H=$(cd "$(dirname "$0")" && pwd)
F=$(cd "$H/.." && pwd)
VEC=${VEC:-$(cd "$F/../model/vectors" && pwd)}
PY="${PY:-python3}"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
PRIM=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
OUT=$H/out
mkdir -p "$OUT"
L=$(mktemp -d "${TMPDIR:-/tmp}/rad_ddc.XXXXXX")
trap 'rm -rf "$L"' EXIT
rc=0

# 1. table
mkdir -p "$L/lut"
"$PY" -I "$F/rad/gen_lut.py" "$L/lut" > /dev/null
cmp -s "$L/lut/rad_lut_init.vh" "$F/rad/rad_lut_init.vh" && cmp -s "$L/lut/rad_lut.hex" "$F/rad/rad_lut.hex" \
    && echo "table: rad_lut_init.vh, rad_lut.hex = gen_lut.py ✅" || { echo "table is stale: run rad/gen_lut.py"; rc=1; }

# DPX9B model from the Gowin library (this module only)
GW=0
if [ -f "$PRIM" ]; then
    for m in DPX9B SDPB; do awk -v m="$m" '$0 ~ "^module " m " " {p=1} p{print} p&&/^endmodule/{exit}' "$PRIM"; done > "$L/dpx9b.v"
    grep -q '^module DPX9B' "$L/dpx9b.v" && GW=1
fi
[ $GW = 1 ] && echo "DPX9B: $PRIM" || echo "🟡 no Gowin prim_sim.v ($PRIM) — behavioural table only"

# run <tag> <vector dir> <set> <rad_ddc.v> <table variant: gw|beh>  → the result line
run() {
    tag=$1; vd=$2; set_=$3; src=$4; lut=$5
    d=$L/r_$tag; mkdir -p "$d"
    "$PY" -I "$H/cfg2vh.py" "$vd/${set_}_cfg.json" "$d/cfg.vh" > "$d/cfg.txt" || { echo "$tag: cfg2vh refused"; return 1; }
    if [ "$lut" = gw ]; then X="$L/dpx9b.v"; D=""; else X=""; D="-DRAD_LUT_BEH"; fi
    "$IV/iverilog" -g2012 $D -DRAD_LUT_HEX=\"$F/rad/rad_lut.hex\" -I "$d" -I "$F/rad" -o "$d/tb.vvp" \
        "$H/tb_ddc.v" "$src" "$F/rad/rad_lut2.v" "$F/rad/rad_dly2.v" $X > "$d/build.txt" 2>&1 || { cat "$d/build.txt"; echo "$tag: build failed"; return 1; }
    ( cd "$d" && "$IV/vvp" -n tb.vvp +in="$vd/${set_}_in.hex" +stage="$vd/${set_}_stage.txt" +out="$vd/${set_}_out.txt" > log.txt 2>&1 )
    cat "$d/build.txt" "$d/cfg.txt" "$d/log.txt" > "$OUT/$tag.log"
    grep -q 'RESULT: PASS' "$d/log.txt"
}

# 2. sets P = 8
SETS="fm dab edge0 edge1 edge2 edge3"
for s in $SETS; do
    for lut in gw beh; do
        [ $lut = gw ] && [ $GW = 0 ] && continue
        if run "${s}_$lut" "$VEC" "$s" "$F/rad/rad_ddc.v" $lut; then r=PASS; else r=ERRORS; rc=1; fi
        echo "== $s ($lut): $r | $(grep 'latency' "$OUT/${s}_$lut.log" | sed 's/.*latency/latency/') | $(grep -o 'saturated samples: [0-9]*' "$OUT/${s}_$lut.log")"
        [ $r = PASS ] || grep -a -E 'MISMATCH|COUNT|RESULT|rror' "$OUT/${s}_$lut.log" | head -6
    done
done

# 3. sets P = 16
"$PY" -I "$H/gen_p16.py" "$L/p16" > /dev/null
LP16=beh; [ $GW = 1 ] && LP16=gw
for s in p16fm p16e0 p16e1; do
    if run "${s}_$LP16" "$L/p16" "$s" "$F/rad/rad_ddc.v" $LP16; then r=PASS; else r=ERRORS; rc=1; fi
    echo "== $s ($LP16): $r | $(grep 'latency' "$OUT/${s}_$LP16.log" | sed 's/.*latency/latency/')"
    [ $r = PASS ] || grep -a -E 'MISMATCH|COUNT|RESULT|rror' "$OUT/${s}_$LP16.log" | head -6
done

# 3a. variant RG (R3-b round 4: lane gain correction, GAIN = 1; gen_rg.py — ddc.run_RG; rgzero: d = 0 = variant R)
"$PY" -I "$H/gen_rg.py" "$L/rg" > "$L/rg.txt" && cat "$L/rg.txt"
for s in rgdab rgedge rgedge2 rgzero; do
    if run "${s}_gw" "$L/rg" "$s" "$F/rad/rad_ddc.v" gw; then r=PASS; else r=ERRORS; rc=1; fi
    echo "== $s (gw, GAIN 1): $r | $(grep 'latency' "$OUT/${s}_gw.log" | sed 's/.*latency/latency/')"
    [ $r = PASS ] || grep -a -E 'MISMATCH|COUNT|RESULT|rror' "$OUT/${s}_gw.log" | head -6
done
sed '/MUT_G/s/17.sd2048/17'"'"'sd2047/' "$F/rad/rad_ddc.v" > "$L/mutg.v"
cg=""; for s in rgdab rgedge rgedge2; do run "mutG_$s" "$L/rg" "$s" "$L/mutg.v" gw || cg="$cg $s"; done
[ -n "$cg" ] && echo "== mutant G (correction rounding +2047): caught on:$cg ✅" || { echo "== mutant G: NOT CAUGHT"; rc=1; }

# 4. mutants: tag | what | sed
mut() {
    n=$1; what=$2; ex=$3
    sed "$ex" "$F/rad/rad_ddc.v" > "$L/mut$n.v"
    if cmp -s "$L/mut$n.v" "$F/rad/rad_ddc.v"; then echo "mutant $n not applied"; rc=1; return; fi
    caught=""
    for s in $SETS; do run "mut${n}_$s" "$VEC" "$s" "$L/mut$n.v" beh || caught="$caught $s"; done
    if [ -n "$caught" ]; then
        first=$(echo $caught | cut -d' ' -f1)
        echo "== mutant $n ($what): caught on:$caught ✅ | $(grep -a -m1 -E 'MISMATCH|EXTRA|COUNT' "$OUT/mut${n}_$first.log")"
    else
        echo "== mutant $n ($what): NOT CAUGHT"; rc=1
    fi
}
mut 1 "S5 rounding: +127 instead of +128" '/MUT1/s/1 << (D2 - 1)/(1 << (D2 - 1)) - 1/'
mut 2 "R2 one larger" '/MUT2/s/(cur == c_r2m1)/(cur == c_r2m1 + 7'"'"'d1)/'
mut 3 "NSIN sign" '/MUT3/s/= d4\[18\*k     +: 9\];/= 9'"'"'d0 - d4[18*k +: 9];/'
mut 4 "output rounding: without +1 (truncation)" '/MUT4/s/((r1 + 1) >>> 1)/(r1 >>> 1)/'
mut 5 "start does not clear the CIC1 (I) memory" '/MUT5/s/clr ? {WI{1.b0}} : ui/ui/'
mut 6 "start does not clear comb 1 memory" '/MUT6/s/if (fz\[0\])/if (1'"'"'b0)/'

echo
[ $rc = 0 ] && echo "RESULT run_ddc: PASS (all sets bit for bit, mutants caught)" || echo "RESULT run_ddc: ERRORS"
exit $rc
