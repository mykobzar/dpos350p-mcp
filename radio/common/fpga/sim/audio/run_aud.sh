#!/bin/bash
# fnirsi-fm R3-v: rad_aud audio testbench (common/fpga/rad/rad_audio.v) against the aud_model.py reference bit for bit. PC only.
#   bash radio/common/fpga/sim/audio/run_aud.sh [quick]   → exit 0: all runs correct and all mutants caught
# What it does (working dir from mktemp, removed afterwards; results in sim/audio/out/, summary in out/run_aud.txt):
#   1. sample streams: aud_model.py gen;
#   2. testbench build with the SDPB model from Gowin prim_sim.v and pointer bit skew (RAD_AUD_SKEW);
#   3. scenarios 1…8 × clocks (A — 50 MHz / 192 kHz, as on the device; B — 62.5 / 1.92 MHz; C — 57.8 / 5.5 MHz;
#      D — 62.5 / 50 MHz; E — 50 / 15.85 MHz), clk_dac phase and jitter depend on the run number; each run: testbench checks +
#      comparison with the reference (aud_model.py check);
#   4. mutants (sed on the MUTn marks in a copy of rad_audio.v; the source is not changed): each must fail in at least one run
#      (without clocks A — to save time);
#   5. resource estimate by yosys synth_gowin → out/yosys_aud.txt (only a guide: Gowin packing differs).
set -e
H=$(cd "$(dirname "$0")" && pwd)
F=$(cd "$H/../.." && pwd)
PY="${PY:-python3}"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
PRIM=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
NJ=${NJ:-$(nproc)}
OUT=$H/out
mkdir -p "$OUT"
rm -f "$OUT"/*.log
L=$(mktemp -d "${TMPDIR:-/tmp}/rad_aud.XXXXXX")
trap 'rm -rf "$L"' EXIT
SUM=$OUT/run_aud.txt
: > "$SUM"
say() { echo "$*" | tee -a "$SUM"; }
rc=0

"$PY" -I "$H/aud_model.py" gen "$L/st"
awk '/^module SDPB /{p=1} p{print} p&&/^endmodule/{exit}' "$PRIM" > "$L/sdpb.v"
grep -q '^module SDPB' "$L/sdpb.v" || { echo "no SDPB model in $PRIM"; exit 1; }
say "SDPB: $PRIM; iverilog: $IV; $(date -I)"

# runs: <tag> <scenario> <ts> <td> <extra parameters>
cfg() {
    case $1 in
        A) echo "20 5208.333";; B) echo "16 520.833";; C) echo "17.3 181.7";; D) echo "16 20";; E) echo "20 63.1";;
    esac
}
RUNS="1:A 1:B 2:A 2:B 2:C 3:B 3:C 3:E 4:B 4:C 5:B 5:C 6:A 6:B 6:C 7:B 7:C 7:D 7:E 8:B 8:C 8:D 8:E 8:B2 8:D2"
[ "$1" = quick ] && RUNS="1:B 2:B 3:B 4:B 5:B 6:B 7:D 8:D"

build() {   # <rad_audio.v> <vvp>
    "$IV/iverilog" -g2012 -DRAD_AUD_SIM -DRAD_AUD_SKEW -o "$2" "$H/tb_aud.v" "$1" "$L/sdpb.v" > "$2.build" 2>&1 \
        || { cat "$2.build"; return 1; }
}
# one run: <vvp> <scenario:clocks> <dir> → result line in <dir>/res
one() {
    vvp=$1; sc=${2%%:*}; ck=${2#*:}; d=$3
    mkdir -p "$d"
    c=${ck%2}; seed=1; [ "$c" != "$ck" ] && seed=2
    set -- $(cfg "$c"); ts=$1; td=$2
    extra="+np=12"; [ "$c" = A ] && extra="+np=5"
    [ "$sc" = 8 ] && extra="$extra +nit=220"
    vc=""; [ "$sc" = 3 ] && vc="--need-vclamp"
    "$IV/vvp" -n "$vvp" +scen=$sc +seed=$seed +ts=$ts +td=$td +jit=0.2 $extra +odir="$d" +sdir="$L/st" > "$d/log.txt" 2>&1 || true
    "$PY" -I "$H/aud_model.py" check "$d" $vc >> "$d/log.txt" 2>&1 || true
    if grep -q 'RESULT: PASS' "$d/log.txt" && grep -q 'MODEL: PASS' "$d/log.txt"; then echo PASS > "$d/res"; else echo ERRORS > "$d/res"; fi
    rm -f "$d/dac.log" "$d/acc.log"
}
export IV PY H L
export -f one cfg

# ---- 3. scenarios
build "$F/rad/rad_audio.v" "$L/tb.vvp"
for r in $RUNS; do echo "$L/tb.vvp $r $L/run_$(echo $r | tr : _)"; done | xargs -P "$NJ" -L1 bash -c 'one "$0" "$1" "$2"'
say ""
say "== scenarios (scenario:clocks)"
for r in $RUNS; do
    t=$(echo $r | tr : _); d=$L/run_$t
    cp "$d/log.txt" "$OUT/S$t.log"
    res=$(cat "$d/res")
    [ "$res" = PASS ] || rc=1
    say "S$r: $res | $(grep -o 'ratio [0-9.]*' "$d/log.txt") | $(grep -o 'clk_dac clocks [0-9]*' "$d/log.txt" | head -1) | $(grep -o 'mismatches [0-9]*' "$d/log.txt") | $(grep -o 'largest |v| [0-9]*' "$d/log.txt") | $(grep -o 'underruns [0-9]*, watchdog [0-9]*' "$d/log.txt" | tail -1) | $(grep -o 'output window active [0-9]*' "$d/log.txt") | $(grep -o 'step outside PLAY (target 0) [0-9]*' "$d/log.txt") | $(grep -o 'beyond the target step [0-9]*' "$d/log.txt") | ramp-down/off $(grep -o 'on underrun [0-9]*' "$d/log.txt" | grep -o '[0-9]*')/$(grep -o 'switch-off [0-9]* clocks' "$d/log.txt" | grep -o '[0-9]*')"
    [ "$res" = PASS ] || grep -a -E 'ERROR[ :]|MISMATCH|MODEL|: NO$' "$d/log.txt" | head -5 | tee -a "$SUM"
done

# ---- 4. mutants
MRUNS=$(for r in $RUNS; do case $r in *:A) ;; *) echo $r;; esac; done)
mut() {   # <name> <description> <sed expressions...>
    name=$1; desc=$2; shift 2
    src=$L/$name.v
    sed "$@" "$F/rad/rad_audio.v" > "$src"
    if cmp -s "$src" "$F/rad/rad_audio.v"; then say "$name: sed did not change the source — RUNNER ERROR"; rc=1; return; fi
    build "$src" "$L/$name.vvp" || { say "$name: does not build"; rc=1; return; }
}
MUTS="M1 M2 M3 M4 M5 M6 M7 M8 M9 M10"
mut M1 "input limit removed at the top"                 -e '/MUT1/s/s_in > LP16/1'"'"'b0/'
mut M2 "output window removed at the top"               -e '/MUT2/s/tv > LP16/1'"'"'b0/'
mut M3 "slew skipped (jump on target change)"           -e '/MUT3/s/t - w/14'"'"'sd0/'
mut M4 "watchdog does not clear the enable (neither the bit nor the inhibit)" -e '/MUT4\*/s/en <= 1.b0;/;/' -e '/MUT4b/s/ \&\& !wd_blk//'
mut M5 "watchdog does not reset bit 0 of 0x0900"        -e '/MUT4\*/s/en <= 1.b0;/;/'
mut M6 "pointers in binary instead of Gray code"        -e '/MUT6/s/[bg]2[gb](/(/'
mut M7 "output enabled after load"                      -e '/MUT7/s/1.b0/1'"'"'b1/'
mut M8 "k = 8 also when switching off"                  -e '/MUT8/s/g >>> 11/g >>> 8/'
mut M9 "no watchdog"                                    -e '/MUT9/s/active \&\& !alive_r \&\& tick \&\& wdc == WD_T - 1/1'"'"'b0/'
mut M10 "RESUME accepted and changed outside OFF"       -e '/MUT10a/s/!noff_s\[1\] \&\& //' -e '/MUT10b/s/ \&\& st == S_OFF//'
for m in $MUTS; do [ -f "$L/$m.vvp" ] && for r in $MRUNS; do echo "$L/$m.vvp $r $L/mut_${m}_$(echo $r | tr : _)"; done; done \
    | xargs -P "$NJ" -L1 bash -c 'one "$0" "$1" "$2"'
say ""
say "== mutants (each must fail)"
for m in $MUTS; do
    caught=""
    for r in $MRUNS; do
        d=$L/mut_${m}_$(echo $r | tr : _)
        [ -f "$d/res" ] && [ "$(cat "$d/res")" = ERRORS ] && caught="$caught S$r"
    done
    desc=$(grep -o "^mut $m \"[^\"]*\"" "$0" | sed 's/^mut [^ ]* //')
    if [ -n "$caught" ]; then
        first=$(echo $caught | cut -d' ' -f1 | sed 's/^S//; s/:/_/')
        why=$(grep -a -m1 -E 'ERROR[ :]|MISMATCH' "$L/mut_${m}_$first/log.txt" | cut -c1-150)
        say "$m $desc: caught in$caught"
        say "    first: $why"
    else
        say "$m $desc: NOT CAUGHT"; rc=1
    fi
done

# ---- 5. resources
YS=$IV/yosys
if [ -x "$YS" ]; then
    "$YS" -q -l "$L/ys.log" -p "read_verilog -sv $F/rad/rad_audio.v; synth_gowin -family gw1n -top rad_aud -noiopads; tee -o $OUT/yosys_aud.txt stat" > /dev/null 2>&1 || true
    say ""
    say "== yosys synth_gowin (estimate): $(sed '/design hierarchy/,$d' "$OUT/yosys_aud.txt" | awk '/LUT[1-4]$/{l+=$1} /MUX2_LUT/{m+=$1} / ALU$/{a+=$1} /DFF/{d+=$1} /SDPB/{b+=$1} END{print "LUT", l, "MUX2", m, "ALU", a, "FF", d, "SDPB", b}')"
fi
say ""
[ $rc = 0 ] && say "RESULT: all PASS, all mutants caught" || say "RESULT: THERE ARE ERRORS"
exit $rc
