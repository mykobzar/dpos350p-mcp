#!/bin/bash
# fnirsi-fm R3-b: RADIO TOP-level testbench (all of radio.v: base copy + rad_part + rad_aud) — approach and testbench of the base mcpscope/tools/f1/run_sim.sh
# (tb_f1.v, models_f1.v, csi_s1.v, cpu_s1.vh — copies in a temp dir, the base is only read): power and button (Pit-1…Pit-5:
# btn, btn_p5/btn_m5 — OSC ±5 %, btnclk, offslow/offfast), exchange without the ADC clock (noclk, ±5 %), clock lost mid-exchange (clkchg),
# fast strobe (oscfast) and its mutant (oscfast_mut — must fail), exchange with the clock (vec950). tb_f1.v checks the port E output conditions
# in EVERY run on every change of PE1/PE2/PE3 (lines 75-76). Vectors — gen_r6.py (RADIO identity). BSRAM models — SDPB,
# DPX9B from Gowin prim_sim.v (the base SDPB model does not support 8 bit and bypass, which the ring and rad_dly2 need).
#   bash run_top.sh [run…]   → 0: all results correct, mutant caught; logs in sim/top/out/
set -e
H=$(cd "$(dirname "$0")" && pwd); F=$(cd "$H/../.." && pwd)
T=$(cd "$(dirname "$0")/../../../../.." && pwd)/mcpscope/tools
PY=${PY:-python3}; PYB=${PYB:-python3}
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
PRIM=${PRIM:-$HOME/opt/fpga/gowin_std/IDE/simlib/gw1n/prim_sim.v}
OUT=$H/out${V:+_v$V}; mkdir -p "$OUT"
L=$(mktemp -d "${TMPDIR:-${DPOS_DATA:-$HOME/dpos-data}/scratch/fnirsi-fm}/rad_top.XXXXXX"); S=$L/src; mkdir -p "$S"
trap 'rm -rf "$L"' EXIT
mkdir -p "$S"; [ "$V" = 2 ] && { cp "$F/radio.v" "$L/r.v"; } ; for M in 950; do mkdir -p "$S/v$M"; RADIO_V="$V" PYTHONDONTWRITEBYTECODE=1 "$PYB" -B "$H/gen_r6.py" "$S/v$M" --msps $M > "$L/vec_$M.json"; done
awk '/^module SDPB\(/{skip=1} !skip{print} skip&&/^endmodule/{skip=0}' "$T/f1/models_f1.v" > "$S/models.v"
for m in SDPB DPX9B; do awk -v m="$m" '$0 ~ "^module " m " " {p=1} p{print} p&&/^endmodule/{exit}' "$PRIM"; done >> "$S/models.v"
[ "$(grep -c '^module SDPB' "$S/models.v")" = 1 ] || { echo "SDPB model not replaced"; exit 2; }
cp "$T/f1/tb_f1.v" "$T/c1/sim/cpu_s1.vh" "$T/c1/sim/csi_s1.v" "$S/"
# tb_f1.v copy: the "after load" check expects pin 41 = 1 (BASE); for RADIO it is 0 (R1 §2.3, s9_ana HOLD_RST = 0) — only this is changed
sed -i -E "s/\|\| hb !== 1'b1 \|\| p0/|| hb !== 1'b0 || p0/" "$S/tb_f1.v"; grep -q "hb !== 1'b0" "$S/tb_f1.v" || { echo "tb_f1.v edit not applied"; exit 2; }
SRCS="mcb_base.v mcb_bus.v mcb_osc.v mcb_svc.v mcb_rx.v mcb_word.v mcb_out.v s9_ana.v frm_pclk.v"
for f in $SRCS; do cp "$F/base/$f" "$S/"; done
AUD=rad_audio.v; [ -f "$F/rad/rad_audio.v" ] || AUD=rad_audio_stub.v
RS="rad_lut2.v rad_dly2.v rad_ddc.v rad_ring.v rad_frm.v $AUD rad_part.v"
for f in $RS rad_lut_init.vh; do cp "$F/rad/$f" "$S/"; done; cp "$F/radio.v" "$S/"
# V=2 — variant 0xF602 (round 4): the same replacements as build_radio.sh V=2 (USERCODE, ANA_GPWM_OSC)
if [ "$V" = 2 ]; then sed -i -e "s/\.USERCODE(16'hF601)/.USERCODE(16'hF602)/" -e "s/\.ANA_GPWM_OSC(0)/.ANA_GPWM_OSC(1)/" "$S/radio.v"
    [ "$(grep -c "F602\|GPWM_OSC(1)" "$S/radio.v")" -ge 2 ] || { echo "variant 2 not applied"; exit 2; }; fi
# V=3 — variant 0xF603 (review V4): the same replacements as build_radio.sh V=3 (USERCODE, ANA_GPWM_OSC, CH2ODD)
if [ "$V" = 3 ]; then sed -i -e "s/\.USERCODE(16'hF601)/.USERCODE(16'hF603)/" -e "s/\.ANA_GPWM_OSC(0)/.ANA_GPWM_OSC(1)/" -e "s/rad_part #(\.CH2ODD(0), /rad_part #(.CH2ODD(1), /" "$S/radio.v"
    [ "$(grep -c "USERCODE(16'hF603)\|GPWM_OSC(1)\|CH2ODD(1)" "$S/radio.v")" -ge 3 ] || { echo "variant 3 not applied"; exit 2; }; fi
sed 's/^    wire slow = .*$/    wire slow = 1'"'"'b1;   \/\/ MUTANT F1-S/' "$F/base/mcb_osc.v" > "$S/mcb_osc_mut.v"; grep -q MUTANT "$S/mcb_osc_mut.v"
( cd "$S" && sha256sum $SRCS $RS radio.v tb_f1.v models.v > SOURCES.sha256 ); cp "$S/SOURCES.sha256" "$OUT/"
build() { ( cd "$S" && "$IV/iverilog" -g2012 -DOSC_HALF=$1 -DRAD_AUD_SIM -I . -o tb_$2.vvp -s tb models.v $3 csi_s1.v tb_f1.v 2>&1 \
    | grep -v -E 'sorry|timescale|warning|Constant bit select|Replacing select' | head -20 ); }
ALL="$(echo $SRCS | sed 's/mcb_osc.v//') $RS radio.v"
for HALF in 8000 7619 8421; do build $HALF $HALF "mcb_osc.v $ALL"; done
build 8000 mut "mcb_osc_mut.v $ALL"
cat > "$L/runs.txt" <<R
vec950 8000 +SCEN=vec +MSPS=950 v950
noclk 8000 +SCEN=noclk +NOCLK v950
noclk_p5 7619 +SCEN=noclk +NOCLK v950
noclk_m5 8421 +SCEN=noclk +NOCLK v950
offslow 8000 +SCEN=offslow +NOCLK v950
offfast 8000 +SCEN=offfast +MSPS=950 v950
clkchg 8000 +SCEN=clkchg +MSPS=950 v950
btn 8000 +SCEN=btn +NOCLK v950
btn_p5 7619 +SCEN=btn +NOCLK v950
btn_m5 8421 +SCEN=btn +NOCLK v950
btnclk 8000 +SCEN=btnclk +MSPS=950 v950
oscfast 8000 +SCEN=oscfast +NOCLK v950
oscfast_mut mut +SCEN=oscfast +NOCLK v950
R
RUNS="${*:-$(cut -d' ' -f1 "$L/runs.txt" | tr '\n' ' ')}"
for R in $RUNS; do grep "^$R " "$L/runs.txt"; done | while read N HA A1 A2 V; do echo "$N $HA $A1 $A2 $V"; done > "$S/plan.txt"
( cd "$S" && xargs -P 8 -L 1 sh -c 'mkdir -p r_$0 && cd r_$0 && cp ../$4/*.hex . && timeout 5400 '"$IV"'/vvp -n ../tb_$1.vvp $2 $3 > log.txt 2>&1; true' < plan.txt )
rc=0
for R in $RUNS; do
  cp "$S/r_$R/log.txt" "$OUT/top_$R.log" || true
  r=$(grep -a -E 'RESULT' "$OUT/top_$R.log" | tail -1)
  echo "== $R: ${r:-NO VERDICT LINE}"
  case "$R:$r" in oscfast_mut:*ERRORS*) echo "   mutant caught (as expected)";; oscfast_mut:*) rc=1; echo "   MUTANT NOT CAUGHT";;
    *:*PASS*) ;; *) rc=1; grep -a -v '^\[t = ' "$OUT/top_$R.log" | head -8;; esac
  grep -a -c "OUTPUT CONDITION" "$OUT/top_$R.log" | sed 's/^/   port E output condition violations: /'
done
[ $rc = 0 ] && echo "RESULT run_top: PASS" || echo "RESULT run_top: ERRORS"
exit $rc
