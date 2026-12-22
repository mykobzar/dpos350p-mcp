#!/bin/bash
# fnirsi-fm 0xF603: CH2 layout testbench (tb_ch2.v): the real mcb_word of the base copy with the radio.v lane clocks + rad_part; different
# data on CH1 and CH2. PC only (iverilog/vvp).  bash common/fpga/sim/run_ch2.sh  → 0: CH2ODD = 1 correct, mutant "as F602"
# (CH2ODD = 0) caught. Logs in sim/out/ch2_*.log, summary in sim/out/run_ch2.txt.
set -e
H=$(cd "$(dirname "$0")" && pwd); F=$(cd "$H/.." && pwd)
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
PRIM=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
OUT=$H/out; mkdir -p "$OUT"
L=$(mktemp -d "${TMPDIR:-${DPOS_DATA:-$HOME/dpos-data}/scratch/fnirsi-fm}/rad_ch2.XXXXXX"); trap 'rm -rf "$L"' EXIT
for m in SDPB DPX9B; do awk -v m="$m" '$0 ~ "^module " m "[ (]" {p=1} p{print} p&&/^endmodule/{exit}' "$PRIM"; done > "$L/prim.v"
# lane clock parameters come from radio.v (the same as in the build)
pat=$(grep -oE "\.CLK_PAT\(\{[^}]*\}\)" "$F/radio.v" | sed 's/^\.CLK_PAT(//; s/)$//')
oddr=$(grep -oE "\.CLK_ODDR\([^)]*\)" "$F/radio.v" | sed 's/^\.CLK_ODDR(//; s/)$//')
oa=$(grep -oE "\.ODDR_A\([^)]*\)" "$F/radio.v" | sed 's/^\.ODDR_A(//; s/)$//')
[ -n "$pat" ] && [ -n "$oddr" ] && [ -n "$oa" ] || { echo "bus clock parameters not found in radio.v"; exit 2; }
echo "localparam [63:0] CLK_PAT = $pat; localparam [7:0] CLK_ODDR = $oddr; localparam integer ODDR_A = $oa;" > "$L/ch2_par.vh"
AUD=$F/rad/rad_audio.v; [ -f "$AUD" ] || AUD=$F/rad/rad_audio_stub.v
rc=0
{
echo "bus clocks of radio.v: CLK_PAT $pat, CLK_ODDR $oddr, ODDR_A $oa"
for v in 1 0; do
    "$IV/iverilog" -g2012 -DRAD_AUD_SIM -DCH2ODD=$v -I "$L" -I "$F/rad" -o "$L/tb$v.vvp" -s tb "$H/tb_ch2.v" "$F/base/mcb_word.v" "$F/rad/rad_part.v" "$F/rad/rad_frm.v" \
        "$F/rad/rad_ring.v" "$F/rad/rad_ddc.v" "$F/rad/rad_lut2.v" "$F/rad/rad_dly2.v" "$AUD" "$F/base/frm_pclk.v" "$L/prim.v" "$H/ch2_prim.v" > "$L/b$v.txt" 2>&1 || { cat "$L/b$v.txt"; echo "testbench build failed"; rc=1; }
    ( cd "$L" && "$IV/vvp" -n tb$v.vvp > log$v.txt 2>&1 ) || true
    cat "$L/b$v.txt" "$L/log$v.txt" > "$OUT/ch2_$v.log"
done
grep -a -E "slot order|core input: [0-9]+ clocks checked|snapshot [0-9]|RESULT" "$L/log1.txt" | sed 's/^/  /'
if grep -q 'RESULT: PASS' "$L/log1.txt"; then echo "== 0xF603 (CH2ODD = 1): PASS"; else echo "== 0xF603 (CH2ODD = 1): ERRORS"; grep -a -E 'ERROR[ :]' "$L/log1.txt" | head -5; rc=1; fi
if grep -q 'RESULT: ERRORS' "$L/log0.txt"; then echo "== mutant \"as 0xF602\" (CH2ODD = 0, bytes 8…15): caught ✅ | $(grep -a -m1 -E 'ERROR[ :]' "$L/log0.txt" | cut -c1-140); $(grep -a RESULT "$L/log0.txt")"
else echo "== mutant \"as 0xF602\": NOT CAUGHT"; rc=1; fi
[ $rc = 0 ] && echo "RESULT run_ch2: PASS" || echo "RESULT run_ch2: ERRORS"
} 2>&1 | tee "$OUT/run_ch2.txt"
grep -q "RESULT run_ch2: PASS" "$OUT/run_ch2.txt"
