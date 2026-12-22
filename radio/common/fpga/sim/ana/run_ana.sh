#!/bin/bash
# fnirsi-fm R3-b round 4: testbench of the s9_ana copy with GPWM_OSC = 1 (tb_ana.v) at OSC 62.5 MHz and ±5 % + mutants "generator PWM from SCLK"
# and "OSC does not take the duty cycle" (must fail). Logs in sim/ana/out/, summary in out/run_ana.txt.
set -e
H=$(cd "$(dirname "$0")" && pwd); F=$(cd "$H/../.." && pwd)
IV=${IV:-$HOME/opt/fpga/oss-cad-suite/bin}
OUT=$H/out; mkdir -p "$OUT"
L=$(mktemp -d "${TMPDIR:-${DPOS_DATA:-$HOME/dpos-data}/scratch/fnirsi-fm}/rad_ana.XXXXXX"); trap 'rm -rf "$L"' EXIT
rc=0
"$IV/iverilog" -g2012 -o "$L/tb.vvp" "$H/tb_ana.v" "$F/base/s9_ana.v"
sed '/MUT_SCLK/s/? {pwm_o, pwm_q\[1:0\]} : pwm_q;/? pwm_q : pwm_q;   \/\/ MUTANT: from SCLK/' "$F/base/s9_ana.v" > "$L/mut.v"; grep -q MUTANT "$L/mut.v"
"$IV/iverilog" -g2012 -o "$L/mut.vvp" "$H/tb_ana.v" "$L/mut.v"
sed '/MUT_GPWM/s/if (gs\[2\] ^ gs\[1\])/if (1'"'"'b0)/' "$F/base/s9_ana.v" > "$L/mut2.v"; grep -q "if (1'b0)" "$L/mut2.v"
"$IV/iverilog" -g2012 -o "$L/mut2.vvp" "$H/tb_ana.v" "$L/mut2.v"
{ for o in 8000 7619 8421; do
    "$IV/vvp" -n "$L/tb.vvp" +osc=$o > "$OUT/ana_$o.log" 2>&1 || true
    r=$(grep RESULT "$OUT/ana_$o.log"); echo "== OSC half-period $o ps: $r"; case $r in *PASS*) ;; *) rc=1; grep -E 'ERROR[ :]' "$OUT/ana_$o.log" | head -3;; esac
  done
  "$IV/vvp" -n "$L/mut.vvp" > "$OUT/ana_mut.log" 2>&1 || true
  if grep -aq "RESULT: ERRORS" "$OUT/ana_mut.log"; then echo "== mutant \"PWM from SCLK\": caught ✅ | $(grep -a -m1 -E 'ERROR[ :]' "$OUT/ana_mut.log" | cut -c1-120)"; else echo "== mutant: NOT CAUGHT"; rc=1; fi
  "$IV/vvp" -n "$L/mut2.vvp" > "$OUT/ana_mut2.log" 2>&1 || true
  if grep -aq "RESULT: ERRORS" "$OUT/ana_mut2.log"; then echo "== mutant \"no transition (OSC does not take the duty cycle)\": caught ✅ | $(grep -a -m1 -E 'ERROR[ :]' "$OUT/ana_mut2.log" | cut -c1-120)"; else echo "== mutant 2: NOT CAUGHT"; rc=1; fi
  [ $rc = 0 ] && echo "RESULT run_ana: PASS" || echo "RESULT run_ana: ERRORS"; } | tee "$OUT/run_ana.txt"
exit $rc
