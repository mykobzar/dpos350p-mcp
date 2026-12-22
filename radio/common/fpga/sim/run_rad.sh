#!/bin/bash
# fnirsi-fm R3-b: testbench of the RADIO-specific part (tb_rad.v) against the ddc.run_R reference bit for bit + mutants. PC only (iverilog/vvp).
#   bash radio/common/fpga/sim/run_rad.sh       → exit 0: all scenarios correct and all mutants caught
# 1. gen_rp.py vectors into a temp dir (sets dabL, fmL, e4; the dabL/fmL prefix is compared with common/model/vectors);
# 2. scenarios (tb_rad.v; input — the mcb_word word with CH1 and CH2 in alternate slots, 0xF603): 1 DAB stream, 1 FM stream, 2 PE1 drops (DAB), 3 overflow (DAB), 4 registers + edges R2 4 S 0 + CH2 snapshot;
#    BSRAM — SDPB and DPX9B models from Gowin prim_sim.v (cut out into the working dir); audio — rad/rad_audio.v (R3-v) if present,
#    otherwise the stub rad/rad_audio_stub.v;
# 3. mutants (sed on the MUT_* marks in copies of rad_part.v / rad_frm.v in the temp dir; the sources are not changed): each must
#    fail at least one scenario. Logs in sim/out/rad_*.log, summary in sim/out/run_rad.txt.
set -e
H=$(cd "$(dirname "$0")" && pwd)
F=$(cd "$H/.." && pwd)
PY="${PY:-python3}"
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
PRIM=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
OUT=$H/out
mkdir -p "$OUT"
L=$(mktemp -d "${TMPDIR:-${DPOS_DATA:-$HOME/dpos-data}/scratch/fnirsi-fm}/rad_part.XXXXXX")
trap 'rm -rf "$L"' EXIT
if [ -z "$RUN_RAD_IN" ]; then RUN_RAD_IN=1 bash "$0" "$@" 2>&1 | tee "$OUT/run_rad.txt"; exit ${PIPESTATUS[0]}; fi
rc=0
"$PY" -I "$H/gen_rp.py" "$L/vec"
for m in SDPB DPX9B; do awk "/^module $m /{p=1} p{print} p&&/^endmodule/{exit}" "$PRIM"; done > "$L/prim.v"
[ "$(grep -c '^module' "$L/prim.v")" = 2 ] || { echo "no SDPB/DPX9B models in $PRIM"; exit 2; }
AUD=$F/rad/rad_audio.v; [ -f "$AUD" ] || AUD=$F/rad/rad_audio_stub.v
echo "audio: $AUD"
cp "$F/rad/rad_part.v" "$F/rad/rad_frm.v" "$L/"

# run <tag> <set> <scenario> <dir with rad_part.v/rad_frm.v>  → 0 if the result line is "RESULT: PASS"
run() {
    tag=$1; set_=$2; sc=$3; src=$4
    d=$L/r_$tag; mkdir -p "$d"
    cp "$L/vec/${set_}_cfg.vh" "$d/cfg.vh"
    "$IV/iverilog" -g2012 -DRAD_AUD_SIM $TBDEF -I "$d" -I "$F/rad" -o "$d/tb.vvp" "$H/tb_rad.v" "$src/rad_part.v" "$src/rad_frm.v" \
        "$F/rad/rad_ring.v" "$F/rad/rad_ddc.v" "$F/rad/rad_lut2.v" "$F/rad/rad_dly2.v" "$AUD" "$F/base/frm_pclk.v" "$L/prim.v" > "$d/build.txt" 2>&1 \
        || { cat "$d/build.txt"; echo "$tag: build failed"; return 1; }
    ( cd "$d" && "$IV/vvp" -n tb.vvp +in="$L/vec/${set_}_in.hex" +exp="$L/vec/${set_}_exp.txt" +scen=$sc > log.txt 2>&1 )
    cat "$d/build.txt" "$d/log.txt" > "$OUT/rad_$tag.log"
    grep -q 'RESULT: PASS' "$d/log.txt"
}

# 2. scenarios (in parallel)
CASES="1:dabG:DAB_stream_lane_corrections 1:dabL:DAB_stream 1:fmL:FM_stream 2:dabL:PE1_falling_edges 3:dabL:overflow 4:e4:registers_edges_snapshot"
for c in $CASES; do
    sc=${c%%:*}; r=${c#*:}; set_=${r%%:*}
    ( run "s${sc}_$set_" "$set_" "$sc" "$L" && touch "$L/ok_s${sc}_$set_" || true ) &
done
# previous layout (CH2ODD = 0, 0xF601/0xF602: the set word as is) — sources of the older builds behave as before
( TBDEF=-DTB_OLD run "old_s1_dabL" dabL 1 "$L" && touch "$L/ok_old1" || true ) &
( TBDEF=-DTB_OLD run "old_s4_e4" e4 4 "$L" && touch "$L/ok_old4" || true ) &
wait
if [ -f "$L/ok_old1" ] && [ -f "$L/ok_old4" ]; then echo "== previous layout CH2ODD = 0 (DAB stream, registers and snapshot): PASS"; else echo "== previous layout CH2ODD = 0: ERRORS"; rc=1; fi
for c in $CASES; do
    sc=${c%%:*}; r=${c#*:}; set_=${r%%:*}; what=${r#*:}
    if [ -f "$L/ok_s${sc}_$set_" ]; then v=PASS; else v=ERRORS; rc=1; fi
    echo "== scenario $sc ($what, $set_): $v | $(grep -a 'scenario [0-9]:' "$OUT/rad_s${sc}_$set_.log" | sed 's/^scenario [0-9]: //')"
    grep -a -E '^(aborts|peak|saturated|raw CH2)' "$OUT/rad_s${sc}_$set_.log" | sed 's/^/     /'
    [ $v = PASS ] || grep -a -E 'ERROR[ :]|RESULT|rror' "$OUT/rad_s${sc}_$set_.log" | head -8
done

# 3. mutants (in parallel): number | what | file | sed | scenarios (number:set) — each must fail at least one
mut() {
    n=$1; what=$2; file=$3; ex=$4; cases=$5
    md=$L/m$n; mkdir -p "$md"; cp "$L/rad_part.v" "$L/rad_frm.v" "$md/"
    sed -i "$ex" "$md/$file"
    echo "$what" > "$md/what"
    if cmp -s "$md/$file" "$L/$file"; then touch "$md/notin"; return; fi
    for c in $cases; do sc=${c%%:*}; set_=${c#*:}
        ( run "m${n}_s$sc" "$set_" "$sc" "$md" || echo "s$sc" >> "$md/caught" ) &
    done
}
mut 1 "R2: upper bound 65" rad_part.v '/MUT_R2/s/(wdq > 8.d64) ? 7.d64/(wdq > 8'"'"'d65) ? 7'"'"'d65/' "4:e4"
mut 2 "I and Q swapped in a sample" rad_part.v '/MUT_IQ/s/{o_q, o_i}/{o_i, o_q}/' "1:dabL"
mut 3 "header XOR without byte 0" rad_part.v '/MUT_XOR/s/hx <= x15(hdr);/hx <= x15(hdr) ^ 8'"'"'h46;/' "1:dabL"
mut 4 "a dropped block gets no number" rad_part.v '/MUT_DROPNO/s/blkno <= blkno + 1.b1;/blkno <= blkno + {15'"'"'d0, ~drop};/' "3:dabL"
mut 5 "an abort frees the slot (the frame is not repeated)" rad_part.v '/MUT_ABRT/s/if (fin)/if (fin | abrt)/; s/nready <= nready + nr_inc - (fin ? 3.d1 : 3.d0);/nready <= nready + nr_inc - ((fin | abrt) ? 3'"'"'d1 : 3'"'"'d0);/' "2:dabL"
mut 6 "START does not change the epoch" rad_part.v '/MUT_EPOCH/s/epoch <= epoch + 1.b1;/epoch <= epoch;/' "1:dabL 4:e4"
mut 7 "no tail: the slot is free right after the last pair" rad_frm.v '/MUT_TAIL/s/if (tcnt == 7.d0)/if (1'"'"'b1)/; s/~bsy \& ~tl \& o_end;/~bsy \& o_end;/; s/wire abort = (bsy | tl) \& ~pe1_s;/wire abort = bsy \& ~pe1_s;/' "2:dabL"
mut 8 "CH2 snapshot: halves of the ring word swapped" rad_part.v '/MUT_RAW/s/mrh == (j \/ 8)/mrh != (j \/ 8)/' "4:e4"
mut 9 "inhibit window after START 4 clocks longer (the first sample at R2 4 is lost)" rad_part.v '/MUT_BLANK/s/5.d22/5'"'"'d26/' "4:e4"
mut 10 "CH2 input as in 0xF602: bytes 8…15 of the word (slots 4…7 = CH1, CH2, CH1, CH2)" rad_part.v '/MUT_CH2/s/assign wch = .*;/assign wch = w128;/' "1:dabL 1:fmL 4:e4"
wait
for n in 1 2 3 4 5 6 7 8 9 10; do
    md=$L/m$n; what=$(cat "$md/what")
    if [ -f "$md/notin" ]; then echo "== mutant $n ($what): NOT APPLIED"; rc=1
    elif [ -f "$md/caught" ]; then
        first=$(head -1 "$md/caught")
        echo "== mutant $n ($what): caught on: $(sort "$md/caught" | tr '\n' ' ')✅ | $(grep -a -m1 -E 'ERROR[ :]' "$OUT/rad_m${n}_$first.log" | cut -c1-150)"
    else echo "== mutant $n ($what): NOT CAUGHT"; rc=1; fi
done

echo
[ $rc = 0 ] && echo "RESULT run_rad: PASS (all scenarios bit for bit, mutants caught)" || echo "RESULT run_rad: ERRORS"
exit $rc
