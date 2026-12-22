#!/bin/bash
# F2-U: C1TEST package of one variant — like F2-R6 (`ref/f2/r6/int/`): build.py ×2 (sums equal), gate_c1 --cal-write --design-kind FAST
# --design-gate-author (without parsing -> mk_manual.py -> with parsing), port E fast/power.
#   bash mcpscope/tools/f2/u_pack.sh <variant name> <UC 4 hex>
set -e
V=$1; UC=$2
ROOT=$(cd "$(dirname "$0")/../../.." && pwd); cd "$ROOT"
PY=${PY:-python3}
O=mcpscope/ref/f2/u/$V; I=$O/int; rm -rf $I; mkdir -p $I
G=$O/gate_pins_author.json; BIN=$O/0000$UC.bin
A="--design $BIN --design-gate $G --design-gate-author --design-kind FAST"
$PY mcpscope/tools/c1/app/build.py --out $I/build $A > $I/build_a.txt 2>&1
$PY mcpscope/tools/c1/app/build.py --out $I/build_b $A > $I/build_b.txt 2>&1
cmp $I/build/SHA256SUMS $I/build_b/SHA256SUMS && echo "build ×2: SHA256SUMS equal" | tee $I/rebuild.txt
cp $I/build_b/SHA256SUMS $I/rebuild_b_SHA256SUMS.txt; rm -rf $I/build_b
(cd $I/build && sha256sum C1TEST/APP.BIN C1TEST/APP.INF C1TEST/FPGA/0000$UC.FPG) > $I/FILES_FOR_DEVICE.sha256
GA="--folder $I/build/C1TEST --cal-write --design $BIN --design-gate $G --design-gate-author --design-kind FAST"
$PY mcpscope/tools/c1/app/check/gate_c1.py $GA --out $I/gate0 > $I/gate0.txt 2>&1 || true
$PY mcpscope/ref/f1/b/mk_manual.py $I/gate0.txt $I/build/listing.lst $(sha256sum $I/build/C1TEST/APP.BIN | cut -c1-64) > $I/pio_manual.txt
grep -c "ANALYSE BY HAND" $I/pio_manual.txt && { echo "there are unparsed lines (ANALYSE BY HAND)"; exit 3; } || true   # the marker of a site the generator could not analyse (as in radio/common/app/check/mk_manual.py)
rc=0
$PY mcpscope/tools/c1/app/check/gate_c1.py $GA --out $I/gate --manual $I/pio_manual.txt --json $I/gate_check.json > $I/gate_check.txt 2>&1 || rc=$?
rm -rf $I/gate0 $I/gate0.txt $I/gate   # gate/ — the gate_c1 rebuild, the same as build/ (verified)
tail -4 $I/gate_check.txt
$PY mcpscope/tools/c1/app/check/porte_run.py --target fast > $I/porte_fast.txt 2>&1 || true
$PY mcpscope/tools/c1/app/check/porte_run.py --target power > $I/porte_power.txt 2>&1 || true
tail -1 $I/porte_fast.txt | grep -q "valid —" && tail -1 $I/porte_power.txt | grep -q "valid —" || rc=1   # as in F2-R6: STROBE/ADDR2 are expected shapes; "valid —" is the porte_run.py verdict string
for f in $I/porte_fast.txt $I/porte_power.txt; do tail -1 $f; done
echo "PACKAGE $V ($UC): code $rc"; cat $I/FILES_FOR_DEVICE.sha256
exit $rc
